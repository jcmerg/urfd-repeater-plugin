// IPSC data packets <-> DMRD, see ipsc/IpscData.h
//
// Follows dmrgo v2.0.8 v2/transport/ipsc/user.go and ipsc2mmdvm ccc0c69 internal/ipsc/translator.go,
// MIT, Copyright (c) 2023-2026 Jacob McSwain
#include "ipsc/IpscData.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "ipsc/IpscConst.h"

RPT_NS_BEGIN

namespace
{
constexpr uint8_t DATA_PRIORITY = 0x01;     // octet 12, of voice 0x02
constexpr uint8_t RTP_FIRST = 0xDD, RTP_NEXT = 0x5D, RTP_LAST = 0x5E;
constexpr uint8_t STATUS_RSSI = 0x40, STATUS_TS2 = 0x80;
constexpr size_t DATA_BITS_OFF = 36, DATA_OCTETS_OFF = 38;
constexpr double INTERVAL_S = 0.060;

uint32_t Get24(const uint8_t *p) { return uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2]; }
void Put(Bytes &b, uint32_t v, int bits)
{
    for (int s = bits - 8; s >= 0; s -= 8)
        b.push_back(uint8_t(v >> s));
}
}   // namespace

CIpscData::CIpscData(uint32_t masterId) : m_MasterId(masterId), m_Rng(std::random_device{}())
{
}

std::optional<SDmrd> CIpscData::Translate(const uint8_t *p, size_t n, uint32_t peerId)
{
    if (n < GV_MIN_LEN)
        return std::nullopt;
    const uint8_t type = p[GV_BURST_TYPE_OFF], info = p[GV_CALL_INFO_OFF];
    const uint8_t ts = (info & TS_CALL_MSK) ? 2 : 1;
    const uint32_t control = uint32_t(p[13]) << 24 | Get24(p + 14);
    SIn &in = m_In[ts];
    const bool open = in.open && in.control == control;
    if (info & END_MSK)
        in.open = false;
    const size_t octets = DataOctets(type);
    if (!IsDataType(type) || n < DATA_OCTETS_OFF + octets || size_t(p[DATA_BITS_OFF] << 8 | p[DATA_BITS_OFF + 1]) != 8 * octets)
        return std::nullopt;
    if (!open)
    {
        in.control = control;
        in.streamId = uint32_t(m_Rng()) | 1;
        in.open = !(info & END_MSK);
    }

    Bytes block(p + DATA_OCTETS_OFF, p + DATA_OCTETS_OFF + octets);
    if (type == DT_RATE_34)   // it is in the packet rotated left by two octets
        std::rotate(block.begin(), block.end() - 2, block.end());
    SDmrd d;
    d.seq = m_Seq++;
    d.src = Get24(p + GV_SRC_SUB_OFF);
    d.dst = Get24(p + GV_DST_GROUP_OFF);
    d.rptr = peerId;
    d.slot = ts;
    d.unit = p[0] != GROUP_DATA;
    d.frameType = 2;
    d.dtypeVseq = type;
    d.streamId = in.streamId;
    d.payload = BuildDataBurst(block.data(), type, 1);
    return d;
}

// octets 0 to 29
Bytes CIpscData::Head(SOut &o, uint8_t ts, bool last)
{
    Bytes b{o.unit ? PRIVATE_DATA : GROUP_DATA};
    Put(b, m_MasterId, 32);
    b.push_back(o.callSeq);
    Put(b, o.src, 24);
    Put(b, o.dst, 24);
    b.push_back(DATA_PRIORITY);
    Put(b, o.control, 32);
    b.push_back(uint8_t((ts == 2 ? TS_CALL_MSK : 0) | (last ? END_MSK : 0)));
    b.push_back(0x80);
    b.push_back(last ? uint8_t(RTP_LAST | (o.first ? 0x80 : 0)) : o.first ? RTP_FIRST : RTP_NEXT);
    Put(b, o.rtpSeq++, 16);
    Put(b, o.rtpTs, 32);
    Put(b, 0, 32);
    o.rtpTs += 480;
    o.first = false;
    return b;
}

void CIpscData::Queue(SOut &o, Bytes packet, uint32_t streamId, bool last, Clock now)
{
    const Clock due = std::max(now, o.free);
    o.queue.push_back({due, std::move(packet), streamId});
    o.free = due + (last ? DATA_AFTER_DATA_S : INTERVAL_S);
    o.last = due;
    if (last)
        o.open = false;
}

// what an XPR 8400 sends when a data call breaks off
void CIpscData::EndCall(uint8_t ts, Clock now)
{
    SOut &o = m_Out[ts];
    Bytes b = Head(o, ts, true);
    b.push_back(BURST_SYNC_LOST);
    b.push_back(ts == 2 ? STATUS_TS2 : 0);
    Put(b, 0, 16);
    Queue(o, std::move(b), 0, true, now);
}

bool CIpscData::HandleOutbound(const SDmrd &d, Clock now)
{
    if (!IsDataDmrd(d))
        return true;
    const uint8_t ts = d.slot == 2 ? 2 : 1;
    SOut &o = m_Out[ts];
    if (o.queue.size() >= DATA_MAX_QUEUE)
        return false;
    if (o.open && o.streamId != d.streamId)
        EndCall(ts, now);
    if (!o.open)
    {
        o.open = o.first = true;
        o.streamId = d.streamId;
        o.unit = d.unit;
        o.src = d.src;
        o.dst = d.dst;
        o.callSeq = ++m_CallSeq;
        o.control = uint32_t(m_Rng());
        o.rtpSeq = uint16_t(m_Rng());
        o.rtpTs = uint32_t(m_Rng());
        o.cc = m_ColourCode;
        o.end = CDataPacketEnd();
    }

    const uint8_t type = d.dtypeVseq;
    Bytes block = DataBurstOctets(d.payload, type);
    const bool last = o.end.Add(block, type);
    if (type == DT_RATE_34)
        std::rotate(block.begin(), block.begin() + 2, block.end());
    Bytes b = Head(o, ts, last);
    b.push_back(type);
    b.push_back(uint8_t(STATUS_RSSI | (ts == 2 ? STATUS_TS2 : 0)));
    Put(b, uint32_t((block.size() + 8) / 2), 16);          // 16-bit words that follow
    Put(b, 0x800A, 16);                                    // an RSSI and the slot type are there
    Put(b, uint32_t(8 * block.size()), 16);
    b.insert(b.end(), block.begin(), block.end());
    b.push_back(0);
    b.push_back(uint8_t(o.cc << 4 | type));
    Put(b, 0, 16);                                         // no RSSI known
    Queue(o, std::move(b), d.streamId, last, now);
    Poll(now);
    return true;
}

std::vector<uint32_t> CIpscData::VoiceOut(uint8_t ts, Clock now)
{
    SOut &o = m_Out[ts == 2 ? 2 : 1];
    std::vector<uint32_t> dropped;
    Streams(o, dropped);
    o.queue.clear();
    o.open = false;
    o.free = now + DATA_AFTER_VOICE_S;
    return dropped;
}

void CIpscData::Streams(const SOut &o, std::vector<uint32_t> &out)
{
    for (const SQueued &q : o.queue)
        if (q.streamId && std::find(out.begin(), out.end(), q.streamId) == out.end())
            out.push_back(q.streamId);
}

std::vector<uint32_t> CIpscData::Waiting() const
{
    std::vector<uint32_t> out;
    for (const SOut &o : m_Out)
        Streams(o, out);
    return out;
}

void CIpscData::Poll(Clock now)
{
    for (uint8_t ts = 1; ts <= 2; ts++)
    {
        SOut &o = m_Out[ts];
        if (o.open && now >= o.last + OUTBOUND_GAP_TIMEOUT_S)
            EndCall(ts, now);
        while (!o.queue.empty() && o.queue.front().due <= now)
        {
            const Bytes packet = std::move(o.queue.front().packet);
            o.queue.pop_front();
            if (m_Send)
                m_Send(packet);
        }
    }
}

Clock CIpscData::NextDeadline() const
{
    Clock next = std::numeric_limits<Clock>::infinity();
    for (const SOut &o : m_Out)
    {
        if (!o.queue.empty())
            next = std::min(next, o.queue.front().due);
        if (o.open)
            next = std::min(next, o.last + OUTBOUND_GAP_TIMEOUT_S);
    }
    return next;
}

RPT_NS_END
