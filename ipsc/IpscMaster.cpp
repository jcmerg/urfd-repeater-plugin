// IPSC master state machine. Port of RYSEN ipsc_master.py (RYSEN 4af599c, GPLv3) and of the session mapping of
// ipsc_proxy.py. Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#include "ipsc/IpscMaster.h"

#include <algorithm>
#include <limits>

#include "ipsc/IpscConst.h"

RPT_NS_BEGIN

namespace
{
uint32_t Get32(const uint8_t *p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

void Put32(Bytes &b, uint32_t v)
{
    for (int s = 24; s >= 0; s -= 8)
        b.push_back(uint8_t(v >> s));
}

std::unique_ptr<CIpscAuth> MakeAuth(const SIpscMasterConfig &c)
{
    return std::unique_ptr<CIpscAuth>(new CIpscAuth(c.authKey ? &*c.authKey : nullptr));
}

// ColourCode<id>
std::optional<uint8_t> ConfiguredColourCode(const SIpscMasterConfig &c, uint32_t peerId)
{
    const auto it = c.colourCodes.find(peerId);
    if (it == c.colourCodes.end())
        return std::nullopt;
    return it->second;
}
}   // namespace

CIpscMaster::CIpscMaster(const SIpscMasterConfig &cfg, CIpscMasterEvents &ev) : m_Cfg(cfg), m_Ev(ev), m_Auth(MakeAuth(cfg))
{
}

// MASTER_REG_REPLY / MASTER_ALIVE_REPLY carry the mode byte and flags of the master (_ts_flags)
void CIpscMaster::PutTsFlags(Bytes &b) const
{
    b.push_back(DEFAULT_IPSC_MODE_BYTE);
    b.insert(b.end(), DEFAULT_IPSC_FLAGS_BYTES.begin(), DEFAULT_IPSC_FLAGS_BYTES.end());
    // deviation from ipsc_master.py, which has voice alone
    if (m_CarriesData)
        b.back() |= FLAG_DATA;
}

void CIpscMaster::SendPacket(const SAddr &to, const Bytes &packet)
{
    m_Ev.Send(to, m_Auth->Sign(packet));
}

bool CIpscMaster::Allowed(uint32_t id, uint32_t ip) const
{
    if (!m_Cfg.allowedIps.empty() && !m_Cfg.allowedIps.count(ip))
        return false;
    if (!m_Cfg.allowedIds.empty() && !m_Cfg.allowedIds.count(id))
        return false;
    return true;
}

void CIpscMaster::ApplyColourCode(SIpscSession &s)
{
    s.ApplyColourSource(ConfiguredColourCode(m_Cfg, s.peerId), m_Cfg.colourCode);
    if (s.voice)
        s.voice->SetColourCode(s.colourCode);
    if (s.data)
        s.data->SetColourCode(s.colourCode);
}

void CIpscMaster::Remove(uint32_t peerId, const char *why)
{
    const auto it = m_Sessions.find(peerId);
    if (it == m_Sessions.end())
        return;
    for (const uint32_t stream : it->second->data->Waiting())
        m_Ev.MessageCut(stream, "the repeater is gone");
    m_Sessions.erase(it);   // the session's voice goes with it (RYSEN resets it when the last peer leaves)
    m_Ev.Removed(peerId, why);
}

void CIpscMaster::Datagram(const uint8_t *p, size_t n, const SAddr &from, Clock now)
{
    // deviation from ipsc_master.py: no PRIN/PRCL proxy messages, the plugin has no proxy process
    if (m_Auth->Enabled())
    {
        if (!m_Auth->Check(p, n))
            return;   // RYSEN logs a warning
        n -= AUTH_DIGEST_LEN;
    }
    if (n == 0)
        return;

    const uint8_t opcode = p[0];
    if (opcode == XCMP_XNL)
    {
        m_Ev.Debug("XCMP/XNL from " + AddrText(from) + " ignored");
        return;
    }

    // any packet of a known peer from its own IP counts as a keep-alive (_touch_ipsc_peer)
    if (n >= 5)
    {
        auto it = m_Sessions.find(Get32(p + 1));
        if (it != m_Sessions.end() && it->second->addr.ip == from.ip)
        {
            it->second->lastKa = now;
            // deviation from ipsc_master.py: the downlink port follows the source port of every authenticated packet
            // from the session's IP (as ipsc_proxy.py does), so a NAT rebind without a new registration does not
            // leave the voice towards the repeater silent
            it->second->addr.port = from.port;
        }
    }

    switch (opcode)
    {
    case MASTER_REG_REQ:     OnRegReq(p, n, from, now); break;
    case MASTER_ALIVE_REQ:   OnAliveReq(p, n, from, now); break;
    case PEER_LIST_REQ:      OnPeerListReq(p, n, from); break;
    case DE_REG_REQ:         OnDeRegReq(p, n, from); break;
    case GROUP_VOICE:        OnVoice(p, n, from, false); break;
    case PRIVATE_VOICE:      OnVoice(p, n, from, true); break;
    case PRIVATE_DATA:       OnData(p, n, from); break;
    case MASTER_REG_REPLY: case PEER_LIST_REPLY: case MASTER_ALIVE_REPLY: case DE_REG_REPLY:
        break;
    default:   // group data and unknown opcodes are dropped
        m_Ev.Debug(OpcodeName(opcode) + " from " + AddrText(from) + " len=" + std::to_string(n) + " dropped");
        break;
    }
}

void CIpscMaster::OnRegReq(const uint8_t *p, size_t n, const SAddr &from, Clock now)
{
    if (n < 6)
        return;
    const uint32_t peerId = Get32(p + 1);
    SIpscPeerStatus status;
    const bool haveStatus = ParseIpscPeerStatus(p, n, status);
    const uint8_t mode = haveStatus ? status.mode : p[5];

    if (!Allowed(peerId, from.ip))
        return;

    auto it = m_Sessions.find(peerId);
    const bool isNew = it == m_Sessions.end();
    if (!isNew && it->second->addr.ip != from.ip)
        return;   // the ID is registered from another IP
    if (isNew && m_Sessions.size() >= m_Cfg.maxRepeaters)
        return;

    if (isNew)
    {
        std::unique_ptr<SIpscSession> s(new SIpscSession);
        s->peerId = peerId;
        s->since = now;
        s->voice.reset(new CIpscVoice(m_Cfg.masterId, m_Cfg.tsPreferCallInfo));
        s->voice->SetSendAlias(m_Cfg.talkerAlias);
        s->data.reset(new CIpscData(m_Cfg.masterId));
        ApplyColourCode(*s);
        SIpscSession *raw = s.get();
        // the session signs and sends what its translator builds, to the address the session has now
        s->voice->SetSend([this, raw](const Bytes &pkt) { SendPacket(raw->addr, pkt); });
        s->data->SetSend([this, raw](const Bytes &pkt) { SendPacket(raw->addr, pkt); });
        it = m_Sessions.emplace(peerId, std::move(s)).first;
    }
    SIpscSession &s = *it->second;
    // deviation from ipsc_master.py: a re-registration with the same ID from the same IP and a new port updates
    // the port and keeps the session; repeaters behind NAT get a new source port after a reconnect
    s.addr = from;
    s.mode = mode;
    if (haveStatus)
        s.status = status;
    s.lastKa = now;

    m_Ev.Registered(s, isNew);

    Bytes reply;
    reply.push_back(MASTER_REG_REPLY);
    Put32(reply, m_Cfg.masterId);
    PutTsFlags(reply);
    // deviation from ipsc_master.py: star topology, the repeater sees only the master as a peer (RYSEN
    // reports the number of registered peers)
    reply.push_back(0x00);
    reply.push_back(0x01);
    reply.insert(reply.end(), IPSC_VER.begin(), IPSC_VER.end());
    SendPacket(from, reply);
    SendPeerList(s, from);
}

void CIpscMaster::OnAliveReq(const uint8_t *p, size_t n, const SAddr &from, Clock now)
{
    if (n < 5)
        return;
    auto it = m_Sessions.find(Get32(p + 1));
    // deviation from ipsc_master.py: the IP must be the session's (RYSEN checks only the ID); star topology,
    // a session belongs to one repeater
    if (it == m_Sessions.end() || it->second->addr.ip != from.ip)
        return;
    SIpscSession &s = *it->second;
    SIpscPeerStatus status;
    if (ParseIpscPeerStatus(p, n, status))
    {
        s.mode = status.mode;
        s.status = status;
    }
    s.lastKa = now;

    Bytes reply;
    reply.push_back(MASTER_ALIVE_REPLY);
    Put32(reply, m_Cfg.masterId);
    PutTsFlags(reply);
    reply.insert(reply.end(), IPSC_VER.begin(), IPSC_VER.end());
    SendPacket(from, reply);
}

void CIpscMaster::OnPeerListReq(const uint8_t *p, size_t n, const SAddr &from)
{
    // deviation from ipsc_master.py: _on_peer_list_req answers any host that has some registered peer;
    // here the ID in the packet must be a session from the sender's IP
    if (n < 5)
        return;
    auto it = m_Sessions.find(Get32(p + 1));
    if (it != m_Sessions.end() && it->second->addr.ip == from.ip)
        SendPeerList(*it->second, from);
}

void CIpscMaster::SendPeerList(const SIpscSession &s, const SAddr &to)
{
    // deviation from ipsc_master.py: star topology, the list holds only the requesting repeater's own entry
    // (RYSEN lists every registered peer); DMRlink expects to find itself in the list
    Bytes reply;
    reply.push_back(PEER_LIST_REPLY);
    Put32(reply, m_Cfg.masterId);
    reply.push_back(0x00);
    reply.push_back(0x0B);
    Put32(reply, s.peerId);
    Put32(reply, s.addr.ip);
    reply.push_back(uint8_t(s.addr.port >> 8));
    reply.push_back(uint8_t(s.addr.port));
    reply.push_back(s.mode);
    SendPacket(to, reply);
}

void CIpscMaster::OnDeRegReq(const uint8_t *p, size_t n, const SAddr &from)
{
    const uint32_t peerId = n >= 5 ? Get32(p + 1) : 0;
    Bytes reply;
    reply.push_back(DE_REG_REPLY);
    Put32(reply, m_Cfg.masterId);
    SendPacket(from, reply);
    // deviation from ipsc_master.py: only the session's own IP can remove it (RYSEN removes by ID alone)
    auto it = m_Sessions.find(peerId);
    if (it != m_Sessions.end() && it->second->addr.ip == from.ip)
        Remove(peerId, "deregistered");
}

void CIpscMaster::OnVoice(const uint8_t *p, size_t n, const SAddr &from, bool privateCall)
{
    if (n < 5)
        return;
    const uint32_t peerId = Get32(p + 1);
    auto it = m_Sessions.find(peerId);
    // _dispatch_ipsc_dmrd: the peer must be registered and the packet from its IP
    if (it == m_Sessions.end() || it->second->addr.ip != from.ip)
        return;
    if (n < GV_MIN_LEN)
        return;
    SIpscSession &s = *it->second;

    s.voice->LearnPeerHeader(p, n, privateCall);
    const uint8_t burstType = p[GV_BURST_TYPE_OFF];
    const uint8_t callInfo = p[GV_CALL_INFO_OFF];
    uint8_t ts;
    if (burstType == VOICE_HEAD || burstType == VOICE_TERM)
        ts = (callInfo & TS_CALL_MSK) ? 2 : 1;
    else
        ts = (burstType & 0x80) ? 2 : 1;

    std::optional<uint8_t> cc;
    auto d = s.voice->Translate(p, n, ts, burstType, privateCall, peerId, &cc);
    // deviation from ipsc_master.py: the colour code of a clean field teaches the session (RYSEN reads none). A
    // header or terminator (its LC RS(12,9)-valid) sets the first value at once; an EMB byte, without any FEC,
    // only when the next clean field agrees
    if (cc)
    {
        const bool trusted = burstType == VOICE_HEAD || burstType == VOICE_TERM;
        const std::string line = s.LearnFromField(*cc, ConfiguredColourCode(m_Cfg, peerId), m_Cfg.colourCode,
                                                  "repeater " + std::to_string(peerId), trusted);
        s.voice->SetColourCode(s.colourCode);
        s.data->SetColourCode(s.colourCode);
        if (!line.empty())
            m_Ev.Info(line);
    }
    if (!d || d->streamId == 0)   // a null stream ID is dropped
        return;
    m_Ev.DmrdIn(s, *d);
}

// deviation from ipsc_master.py, which drops data: private data goes to urfd when that carries it
void CIpscMaster::OnData(const uint8_t *p, size_t n, const SAddr &from)
{
    if (n >= GV_MIN_LEN)
    {
        const auto it = m_Sessions.find(Get32(p + 1));
        if (it != m_Sessions.end() && it->second->addr.ip == from.ip)
        {
            const auto d = it->second->data->Translate(p, n, it->first);
            if (d ? m_Ev.DmrdIn(*it->second, *d) : m_CarriesData && p[GV_BURST_TYPE_OFF] == BURST_SYNC_LOST)
                return;
        }
    }
    m_Ev.Debug(OpcodeName(p[0]) + " from " + AddrText(from) + " len=" + std::to_string(n) + " dropped");
}

void CIpscMaster::SendDmrd(uint32_t peerId, const SDmrd &d, Clock now)
{
    // deviation from ipsc_master.py: each session has its own translator, so the voice for a repeater goes to
    // that repeater only (RYSEN sends to every peer; ipsc_proxy.py kept one master per repeater)
    auto it = m_Sessions.find(peerId);
    if (it == m_Sessions.end())
    {
        if (IsDataDmrd(d))
            m_Ev.MessageCut(d.streamId, "the repeater is gone");
        return;
    }
    if (IsDataDmrd(d))
    {
        if (!it->second->data->HandleOutbound(d, now))
            m_Ev.MessageCut(d.streamId, "too many messages wait");
        return;
    }
    for (const uint32_t stream : it->second->data->VoiceOut(d.slot, now))
        m_Ev.MessageCut(stream, "voice on its timeslot");
    it->second->voice->HandleOutbound(d, now);
}

bool CIpscMaster::IsWaiting(uint32_t streamId) const
{
    for (const auto &kv : m_Sessions)
    {
        const auto waiting = kv.second->data->Waiting();
        if (std::find(waiting.begin(), waiting.end(), streamId) != waiting.end())
            return true;
    }
    return false;
}

void CIpscMaster::Maintenance(Clock now)
{
    std::vector<uint32_t> timedOut;
    for (const auto &kv : m_Sessions)
        if (now - kv.second->lastKa > m_Cfg.keepaliveTimeout)
            timedOut.push_back(kv.first);
    for (uint32_t id : timedOut)
        Remove(id, "timeout");
    for (const auto &kv : m_Sessions)
    {
        kv.second->voice->Poll(now);
        kv.second->data->Poll(now);
    }
}

Clock CIpscMaster::NextDeadline() const
{
    Clock next = std::numeric_limits<Clock>::infinity();
    for (const auto &kv : m_Sessions)
    {
        next = std::min(next, kv.second->lastKa + m_Cfg.keepaliveTimeout);
        next = std::min(next, kv.second->voice->NextDeadline());
        next = std::min(next, kv.second->data->NextDeadline());
    }
    return next;
}

std::vector<const SIpscSession *> CIpscMaster::Sessions() const
{
    std::vector<const SIpscSession *> out;
    for (const auto &kv : m_Sessions)
        out.push_back(kv.second.get());
    return out;
}

// deviation from ipsc_master.py: no counterpart there. Ends one session on request of the host (the admin
// socket), so that an operator can remove a repeater without waiting for its keepalive timeout
bool CIpscMaster::Drop(uint32_t peerId, const char *why)
{
    if (!m_Sessions.count(peerId))
        return false;
    Remove(peerId, why);
    return true;
}

// deviation from ipsc_master.py: no counterpart there, RYSEN reads its config once at start. Here a reload
// (SIGHUP) changes the allow lists, timeout, talker alias switch and key of the running master
void CIpscMaster::Reconfigure(const SIpscMasterConfig &cfg)
{
    // deviation from ipsc_master.py: a new master ID ends every session; the repeaters register again
    // no repeater may see two master IDs: a new one ends every session, the repeaters register again
    if (cfg.masterId != m_Cfg.masterId)
    {
        std::vector<uint32_t> all;
        for (const auto &kv : m_Sessions)
            all.push_back(kv.first);
        m_Cfg = cfg;
        m_Auth = MakeAuth(cfg);
        for (uint32_t id : all)
            Remove(id, "reconfigured");
        return;
    }
    m_Cfg = cfg;
    m_Auth = MakeAuth(cfg);
    std::vector<uint32_t> drop;
    for (const auto &kv : m_Sessions)
    {
        if (!Allowed(kv.first, kv.second->addr.ip))
            drop.push_back(kv.first);
        else
        {
            kv.second->voice->SetSendAlias(cfg.talkerAlias);
            // [IPSC] ColourCode or a ColourCode<id> may have changed
            ApplyColourCode(*kv.second);
        }
    }
    for (uint32_t id : drop)
        Remove(id, "not allowed");
}

RPT_NS_END
