// Hytera RDAC: identity and channel metadata, live slot RSSI and the identification exchange
//
// Port of RYSEN hytera_rdac_meta.py and the RDAC part of hytera_master.py (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#include "hytera/HyteraRdac.h"

#include <array>
#include <cmath>
#include <cstring>
#include <vector>

#include "hytera/HyteraConst.h"
#include "hytera/HyteraWire.h"

RPT_NS_BEGIN

namespace {

constexpr size_t RDAC_IDENTITY_MIN_LEN = 216;
constexpr size_t RDAC_CHANNEL_MIN_LEN  = 37;

// identity response fields (UTF-16LE, NUL terminated): [begin, end)
constexpr size_t FIRMWARE_BEGIN = 56,  FIRMWARE_END = 88;
constexpr size_t CALLSIGN_BEGIN = 88,  CALLSIGN_END = 108;
constexpr size_t HARDWARE_BEGIN = 120, HARDWARE_END = 184;
constexpr size_t SERIAL_BEGIN   = 184, SERIAL_END   = 216;

// channel response
constexpr size_t CHANNEL_MODE_OFFSET = 26;
constexpr size_t CHANNEL_TX_OFFSET   = 29;
constexpr size_t CHANNEL_RX_OFFSET   = 33;

constexpr size_t HRNP_MIN_LEN           = 12;
constexpr size_t HRNP_SEQUENCE_OFFSET   = 6;
constexpr size_t HRNP_LENGTH_OFFSET     = 8;
constexpr size_t HRNP_CHECKSUM_OFFSET   = 10;
constexpr size_t HRNP_BODY_OFFSET       = 12;
constexpr size_t HRNP_TRANSPORT_ACK_LEN = 12;
constexpr size_t HRNP_CALL_STATE_LEN    = 25;

// Live poll body from the IPSC2 capture of RYSEN test_rdac_rssi_poll_matches_ipsc2_and_stamps_the_busy_slot
// (test_hytera_inbound.py, 4af599c). The identification step-4 request uses a different RCP tail and
// does not return slot RSSI.
constexpr uint8_t RDAC_RSSI_REQUEST_BODY[] = {0x02, 0xd4, 0x02, 0x06, 0x00, 0x64, 0x00, 0x00, 0x00, 0x01, 0x80, 0x71, 0x03};
constexpr uint8_t RDAC_RSSI_REPLY_MARK[]   = {0x02, 0xd4, 0x82};
constexpr size_t RDAC_RSSI_REPLY_LEN = 34;
constexpr size_t RDAC_RSSI_TS1_OFFSET = 26;
constexpr size_t RDAC_RSSI_TS2_OFFSET = 30;
// IPSC2 keeps a sample only inside this window. -200 is the idle-slot value.
constexpr float RDAC_RSSI_DBM_MIN = -150.0f;
constexpr float RDAC_RSSI_DBM_MAX = -30.0f;
constexpr double HYTERA_RSSI_POLL_INTERVAL = 1.0;

constexpr int RDAC_STEP_ACTIVE = 14;

// the repeater's HRNP transport ack and its D6 call-state event (hytera_master.py _note_hytera_*)
constexpr uint8_t RDAC_TRANSPORT_ACK_HEAD[] = {0x7e, 0x04, 0x00, 0x10, 0x10, 0x20};
constexpr uint8_t RDAC_CALL_STATE_MARK[]    = {0x02, 0xd6, 0x02};
constexpr size_t RDAC_CALL_STATE_MARK_OFFSET = 12;
constexpr size_t RDAC_CALL_STATE_FLAG_FROM_END = 3;

bool IsHrnpData(const uint8_t *p, size_t n)
{
    return StartsWith(p, n, RDAC_ID_RESPONSE_PREFIX);
}

bool IsStripSpace(uint32_t c)
{
    return (c >= 0x09 && c <= 0x0d) || (c >= 0x1c && c <= 0x20) || c == 0x85 || c == 0xa0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000;
}

void AppendUtf8(std::string &out, uint32_t c)
{
    if (c < 0x80)
        out += char(c);
    else if (c < 0x800)
    {
        out += char(0xc0 | c >> 6);
        out += char(0x80 | (c & 0x3f));
    }
    else if (c < 0x10000)
    {
        out += char(0xe0 | c >> 12);
        out += char(0x80 | ((c >> 6) & 0x3f));
        out += char(0x80 | (c & 0x3f));
    }
    else
    {
        out += char(0xf0 | c >> 18);
        out += char(0x80 | ((c >> 12) & 0x3f));
        out += char(0x80 | ((c >> 6) & 0x3f));
        out += char(0x80 | (c & 0x3f));
    }
}

// _utf16le_field: the fixed-width field up to its first NUL, white space stripped; "" for invalid UTF-16
std::string Utf16leField(const uint8_t *p, size_t begin, size_t end)
{
    std::vector<uint32_t> cps;
    for (size_t i = begin; i + 1 < end; i += 2)
    {
        uint32_t u = uint32_t(p[i]) | uint32_t(p[i + 1]) << 8;
        if (u >= 0xdc00 && u <= 0xdfff)
            return "";   // lone low surrogate
        if (u >= 0xd800 && u <= 0xdbff)
        {
            if (i + 3 >= end)
                return "";
            uint32_t lo = uint32_t(p[i + 2]) | uint32_t(p[i + 3]) << 8;
            if (lo < 0xdc00 || lo > 0xdfff)
                return "";
            u = 0x10000 + ((u - 0xd800) << 10) + (lo - 0xdc00);
            i += 2;
        }
        cps.push_back(u);
    }
    size_t last = cps.size();
    for (size_t i = 0; i < cps.size(); i++)
        if (cps[i] == 0) { last = i; break; }
    size_t first = 0;
    while (first < last && IsStripSpace(cps[first]))
        first++;
    while (last > first && IsStripSpace(cps[last - 1]))
        last--;
    std::string out;
    for (size_t i = first; i < last; i++)
        AppendUtf8(out, cps[i]);
    return out;
}

uint32_t Le32(const uint8_t *p)
{
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

// the two bytes are the high half of a little endian float32, in dBm
float RdacSlotDbm(const uint8_t *p, size_t offset)
{
    uint32_t bits = (uint32_t(p[offset]) | uint32_t(p[offset + 1]) << 8) << 16;
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}

} // namespace

std::optional<SRdacIdentity> ParseRdacIdentity(const uint8_t *p, size_t n)
{
    if (n < RDAC_IDENTITY_MIN_LEN || !IsHrnpData(p, n))
        return std::nullopt;
    SRdacIdentity id;
    id.repeaterId = RdacRepeaterId(p, n).value_or(0);
    id.firmware = Utf16leField(p, FIRMWARE_BEGIN, FIRMWARE_END);
    id.callsign = Utf16leField(p, CALLSIGN_BEGIN, CALLSIGN_END);
    id.hardware = Utf16leField(p, HARDWARE_BEGIN, HARDWARE_END);
    id.serial   = Utf16leField(p, SERIAL_BEGIN, SERIAL_END);
    return id;
}

std::optional<SRdacChannel> ParseRdacChannel(const uint8_t *p, size_t n)
{
    if (n < RDAC_CHANNEL_MIN_LEN || !IsHrnpData(p, n))
        return std::nullopt;
    return SRdacChannel{p[CHANNEL_MODE_OFFSET], Le32(p + CHANNEL_TX_OFFSET), Le32(p + CHANNEL_RX_OFFSET)};
}

std::optional<uint16_t> HrnpChecksum(const Bytes &packet)
{
    if (packet.size() < HRNP_MIN_LEN)
        return std::nullopt;
    Bytes data = packet;
    data[HRNP_CHECKSUM_OFFSET] = 0;
    data[HRNP_CHECKSUM_OFFSET + 1] = 0;
    if (data.size() % 2)
        data.push_back(0);
    uint32_t total = 0;
    for (size_t i = 0; i < data.size(); i += 2)
        total += uint32_t(data[i]) << 8 | data[i + 1];
    while (total > 0xffff)
        total = (total & 0xffff) + (total >> 16);
    return uint16_t(~total & 0xffff);
}

Bytes BuildHrnpAck(uint16_t seq)
{
    Bytes packet = {0x7e, 0x04, 0x00, 0x10, 0x20, 0x10, 0x00, 0x00, 0x00, 0x0c, 0x00, 0x00};
    packet[HRNP_SEQUENCE_OFFSET] = uint8_t(seq >> 8);
    packet[HRNP_SEQUENCE_OFFSET + 1] = uint8_t(seq);
    uint16_t sum = *HrnpChecksum(packet);
    packet[HRNP_CHECKSUM_OFFSET] = uint8_t(sum >> 8);
    packet[HRNP_CHECKSUM_OFFSET + 1] = uint8_t(sum);
    return packet;
}

Bytes BuildRdacRssiRequest(uint16_t seq)
{
    Bytes packet(HRNP_BODY_OFFSET + sizeof RDAC_RSSI_REQUEST_BODY, 0);
    packet[0] = 0x7e;
    packet[1] = 0x04;
    packet[4] = 0x20;
    packet[5] = 0x10;
    packet[HRNP_SEQUENCE_OFFSET] = uint8_t(seq >> 8);
    packet[HRNP_SEQUENCE_OFFSET + 1] = uint8_t(seq);
    packet[HRNP_LENGTH_OFFSET] = uint8_t(packet.size() >> 8);
    packet[HRNP_LENGTH_OFFSET + 1] = uint8_t(packet.size());
    std::memcpy(packet.data() + HRNP_BODY_OFFSET, RDAC_RSSI_REQUEST_BODY, sizeof RDAC_RSSI_REQUEST_BODY);
    uint16_t sum = *HrnpChecksum(packet);
    packet[HRNP_CHECKSUM_OFFSET] = uint8_t(sum >> 8);
    packet[HRNP_CHECKSUM_OFFSET + 1] = uint8_t(sum);
    return packet;
}

// deviation from hytera_rdac_meta.py: a NaN reading gives 0 (no sample); RYSEN's int(round(nan)) raises
// ValueError
uint8_t RdacRssiByte(float dbm)
{
    if (!(dbm >= RDAC_RSSI_DBM_MIN && dbm <= RDAC_RSSI_DBM_MAX))   // also NaN
        return 0;
    long v = std::lrint(-dbm);   // round half to even, as Python's round()
    if (v < 1) v = 1;
    if (v > 255) v = 255;
    return uint8_t(v);
}

std::optional<SRdacRssi> ParseRdacRssi(const uint8_t *p, size_t n)
{
    if (n != RDAC_RSSI_REPLY_LEN || !IsHrnpData(p, n) ||
        std::memcmp(p + HRNP_BODY_OFFSET, RDAC_RSSI_REPLY_MARK, sizeof RDAC_RSSI_REPLY_MARK) != 0)
        return std::nullopt;
    auto sum = HrnpChecksum(Bytes(p, p + n));
    if (!sum || *sum != uint16_t(p[HRNP_CHECKSUM_OFFSET] << 8 | p[HRNP_CHECKSUM_OFFSET + 1]))
        return std::nullopt;
    auto id = RdacRepeaterId(p, n);
    if (!id)
        return std::nullopt;
    return SRdacRssi{*id, RdacRssiByte(RdacSlotDbm(p, RDAC_RSSI_TS1_OFFSET)),
                     RdacRssiByte(RdacSlotDbm(p, RDAC_RSSI_TS2_OFFSET))};
}

CHyteraRdac::CHyteraRdac(SendFn send) : m_send(std::move(send)) {}

uint8_t CHyteraRdac::Rssi(uint8_t ts) const
{
    return (ts == 1 || ts == 2) ? m_rssi[ts - 1] : 0;
}

// deviation from hytera_master.py: no counterpart there; the master restarts a stalled exchange (RYSEN only at a
// new registration)
void CHyteraRdac::Restart()
{
    m_step = 0;
    m_meta = SRdacMeta();
    m_rssiReady = false;
    m_rssi[0] = m_rssi[1] = 0;
}

CHyteraRdac::EEvent CHyteraRdac::Received(const uint8_t *p, size_t n, bool identify, uint32_t peerId)
{
    NoteTransportAck(p, n);
    NoteCallState(p, n);
    NoteRssi(p, n, peerId);
    return identify ? Advance(p, n) : EEvent::NONE;
}

void CHyteraRdac::NoteTransportAck(const uint8_t *p, size_t n)
{
    if (m_step < RDAC_STEP_ACTIVE || n != HRNP_TRANSPORT_ACK_LEN ||
        std::memcmp(p, RDAC_TRANSPORT_ACK_HEAD, sizeof RDAC_TRANSPORT_ACK_HEAD) != 0)
        return;
    uint16_t seq = uint16_t(p[HRNP_SEQUENCE_OFFSET] << 8 | p[HRNP_SEQUENCE_OFFSET + 1]);
    if (!m_lastPoll || seq != *m_lastPoll)
        m_seq = seq;
}

void CHyteraRdac::NoteCallState(const uint8_t *p, size_t n)
{
    if (m_step < RDAC_STEP_ACTIVE || n != HRNP_CALL_STATE_LEN ||
        std::memcmp(p + RDAC_CALL_STATE_MARK_OFFSET, RDAC_CALL_STATE_MARK, sizeof RDAC_CALL_STATE_MARK) != 0)
        return;
    m_send(BuildHrnpAck(uint16_t(p[HRNP_SEQUENCE_OFFSET] << 8 | p[HRNP_SEQUENCE_OFFSET + 1])));
    m_rssiReady = p[n - RDAC_CALL_STATE_FLAG_FROM_END] == 1;
    if (!m_rssiReady)
        m_rssi[0] = m_rssi[1] = 0;
}

void CHyteraRdac::NoteRssi(const uint8_t *p, size_t n, uint32_t peerId)
{
    auto reading = ParseRdacRssi(p, n);
    if (!reading)
        return;
    if (peerId && reading->repeaterId != peerId)
        return;
    m_rssi[0] = reading->ts1;
    m_rssi[1] = reading->ts2;
    m_send(BuildHrnpAck(uint16_t(p[HRNP_SEQUENCE_OFFSET] << 8 | p[HRNP_SEQUENCE_OFFSET + 1])));
}

void CHyteraRdac::PollRssi(Clock now)
{
    if (m_step < RDAC_STEP_ACTIVE || !m_rssiReady)
        return;
    if (now - m_polledAt < HYTERA_RSSI_POLL_INTERVAL)
        return;
    m_polledAt = now;
    uint16_t seq = m_seq;
    uint16_t next = uint16_t(seq + 1);
    m_seq = next ? next : 1;
    m_lastPoll = seq;
    m_send(BuildRdacRssiRequest(seq));
}

void CHyteraRdac::AcceptId()
{
    if (m_step != 3)
        return;
    m_step = 4;
    m_send(Bytes(RDAC_STEP3_REQUEST.begin(), RDAC_STEP3_REQUEST.end()));
}

CHyteraRdac::EEvent CHyteraRdac::Advance(const uint8_t *p, size_t n)
{
    auto send = [this](const auto &a) { m_send(Bytes(a.begin(), a.end())); };
    // The service socket can send keepalive polls during an identity exchange. Only an idle state may use one to
    // begin the sequence; restarting an in-flight exchange loses the metadata.
    switch (m_step)
    {
    case 0:
        if (n == 1 && p[0] == 0x00)
        {
            m_step = 1;
            send(RDAC_STEP0_REQUEST);
        }
        break;
    case 1:
        if (StartsWith(p, n, RDAC_STEP0_RESPONSE))
        {
            m_step = 2;
            send(RDAC_STEP1_REQUEST);
        }
        break;
    case 2:
        if (StartsWith(p, n, RDAC_STEP1_RESPONSE))
            m_step = 3;
        break;
    case 3:
        // deviation from hytera_master.py _advance_rdac_identification: no send and no step change here, the master
        // checks the ID first and then calls AcceptId() (RYSEN sends RDAC_STEP3_REQUEST before it clears a refused peer)
        if (auto id = RdacRepeaterId(p, n))
        {
            m_repeaterId = *id;
            return EEvent::ID;
        }
        break;
    case 4:
        if (IsHrnpData(p, n))
        {
            m_step = 5;
            send(RDAC_STEP4_REQUEST_1);
            send(RDAC_STEP4_REQUEST_2);
        }
        break;
    case 5:
        if (StartsWith(p, n, RDAC_STEP1_RESPONSE))
            m_step = 6;
        break;
    case 6:
        if (IsHrnpData(p, n))
        {
            if (auto id = ParseRdacIdentity(p, n))
            {
                m_meta.firmware = id->firmware;
                m_meta.callsign = id->callsign;
                m_meta.hardware = id->hardware;
                m_meta.serial = id->serial;
            }
            m_step = 7;
            send(RDAC_STEP6_REQUEST_1);
            send(RDAC_STEP6_REQUEST_2);
            return EEvent::IDENTITY;
        }
        break;
    case 7:
        if (StartsWith(p, n, RDAC_STEP1_RESPONSE))
        {
            m_step = 8;
            send(RDAC_STEP7_REQUEST);
        }
        break;
    case 8:
        if (StartsWith(p, n, RDAC_STEP1_RESPONSE))
            m_step = 10;
        break;
    case 10:
        if (IsHrnpData(p, n))
        {
            if (auto ch = ParseRdacChannel(p, n))
                m_meta.channel = *ch;
            m_step = 11;
            send(RDAC_STEP10_REQUEST);
        }
        break;
    case 11:
        if (StartsWith(p, n, RDAC_STEP1_RESPONSE))
            m_step = 12;
        break;
    case 12:
        if (IsHrnpData(p, n))
        {
            // Acknowledge the final metadata response but keep the monitoring session open. The captured FB/FA
            // close exchange would stop the repeater from publishing D6 call-state events.
            m_step = RDAC_STEP_ACTIVE;
            send(RDAC_STEP12_REQUEST_1);
            return EEvent::COMPLETE;
        }
        break;
    default:
        break;
    }
    return EEvent::NONE;
}

RPT_NS_END
