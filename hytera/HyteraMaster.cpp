// Hytera IP Multi-Site master state machine. Port of RYSEN hytera_master.py (P2P lifecycle and media) and of the
// session mapping of hytera_proxy.py (RYSEN 4af599c, GPLv3), Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#include "hytera/HyteraMaster.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>

RPT_NS_BEGIN

namespace
{
std::optional<SHyteraIdentity> IdentityOf(const SHyteraMasterConfig &c, uint32_t ip)
{
    auto it = c.identities.find(ip);
    if (it == c.identities.end())
        return std::nullopt;
    return it->second;
}

// the colour code is not part of it: a session takes a changed CC<n> without a new registration
bool SameIdentity(const std::optional<SHyteraIdentity> &a, const std::optional<SHyteraIdentity> &b)
{
    if (!a || !b)
        return !a && !b;
    return a->id == b->id && a->hmtp == b->hmtp && a->rdac == b->rdac;
}

// hytera_master.py hytera_send_system: `(wire_packet[8] & 0x3f) == 0x02` marks a call start
constexpr uint8_t PACKET_TYPE_MASK = 0x3f;
constexpr uint8_t PACKET_CALL_START = 0x02;

std::string Hex(const uint8_t *p, size_t n)
{
    static const char digits[] = "0123456789abcdef";
    std::string s;
    s.reserve(2 * n);
    for (size_t i = 0; i < n; i++)
    {
        s += digits[p[i] >> 4];
        s += digits[p[i] & 0x0f];
    }
    return s;
}

// the fields of RYSEN's unknown_hytera_media_record, "-" for one the packet does not have
std::string SlotTypeText(const uint8_t *p, size_t n)
{
    const auto slot = MediaSlotType(p, n);
    if (!slot)
        return "-";
    const uint8_t b[2] = {uint8_t(*slot >> 8), uint8_t(*slot)};
    return "0x" + Hex(b, 2);
}

std::string TimeslotText(const uint8_t *p, size_t n)
{
    const auto ts = MediaTimeslot(p, n);
    return "ts" + (ts ? std::to_string(*ts) : std::string("-"));
}

uint16_t WireSlotType(const Bytes &media72)
{
    return media72.size() < MEDIA_SLOT_TYPE_OFFSET + 2
               ? 0
               : uint16_t(media72[MEDIA_SLOT_TYPE_OFFSET] << 8 | media72[MEDIA_SLOT_TYPE_OFFSET + 1]);
}
}   // namespace

CHyteraMaster::CHyteraMaster(const SHyteraMasterConfig &cfg, CHyteraMasterEvents &ev) : m_Cfg(cfg), m_Ev(ev) {}

bool CHyteraMaster::IpAllowed(uint32_t ip) const
{
    return m_Cfg.allowedIps.empty() || m_Cfg.allowedIps.count(ip);
}

bool CHyteraMaster::IdAllowed(uint32_t id) const
{
    return m_Cfg.allowedIds.empty() || m_Cfg.allowedIds.count(id);
}

std::optional<uint32_t> CHyteraMaster::ConfiguredIp(uint32_t id) const
{
    for (const auto &kv : m_Cfg.identities)
        if (kv.second.id == id)
            return kv.first;
    return std::nullopt;
}

std::optional<unsigned> CHyteraMaster::FreePair() const
{
    // hytera_proxy.py _allocate: the lowest free one
    for (unsigned pair = 0; pair < m_Cfg.maxRepeaters; pair++)
    {
        bool used = false;
        for (const auto &kv : m_Sessions)
            used = used || kv.second->pair == pair;
        if (!used)
            return pair;
    }
    return std::nullopt;
}

SHyteraSession *CHyteraMaster::ByPair(unsigned pair)
{
    for (const auto &kv : m_Sessions)
        if (kv.second->pair == pair)
            return kv.second.get();
    return nullptr;
}

SHyteraSession *CHyteraMaster::ByPeerId(uint32_t peerId)
{
    if (peerId == 0)
        return nullptr;
    for (const auto &kv : m_Sessions)
        if (kv.second->peerId == peerId)
            return kv.second.get();
    return nullptr;
}

void CHyteraMaster::Refused(uint32_t ip, const std::string &line)
{
    // deviation from hytera_master.py: logged once per source IP (a refused repeater retries every few seconds)
    if (m_RefusalLogged.count(ip))
        return;
    if (m_RefusalLogged.size() >= MAX_REFUSAL_LOGGED)
        m_RefusalLogged.clear();
    m_RefusalLogged.insert(ip);
    m_Ev.Debug(line);
}

void CHyteraMaster::End(uint32_t ip, const char *why)
{
    auto it = m_Sessions.find(ip);
    if (it == m_Sessions.end())
        return;
    const bool announced = it->second->announced;
    const uint32_t peerId = it->second->peerId;
    Cut(it->second->pacer->Reset(), "the repeater is gone");
    m_Sessions.erase(it);   // voice, pacer and RDAC state go with it, the pair is free again
    m_PoolFullLogged = false;
    m_EarlyMediaLogged.erase(ip);
    m_OutboundDropped.erase(peerId);
    if (announced)
        m_Ev.Removed(peerId, why);
    else
        m_Ev.Debug("session of " + Ipv4Text(ip) + " ended: " + why);
}

void CHyteraMaster::Datagram(EHyteraSocket sock, unsigned pair, const uint8_t *p, size_t n, const SAddr &from, Clock now)
{
    if (n == 0)
        return;
    if (sock == EHyteraSocket::P2P)
        OnP2p(p, n, from, now);
    else
        OnService(sock, pair, p, n, from, now);
}

// hytera_master.py hytera_p2p_received, sessions keyed by the source IP as hytera_proxy.py _from_client_p2p
void CHyteraMaster::OnP2p(const uint8_t *p, size_t n, const SAddr &from, Clock now)
{
    // deviation from hytera_master.py: no PRIN/PRCL proxy control, the plugin has no proxy process
    auto it = m_Sessions.find(from.ip);
    SHyteraSession *s = it == m_Sessions.end() ? nullptr : it->second.get();
    // deviation from hytera_master.py _touch_hytera_peer: every datagram from the session's IP keeps it alive
    if (s)
        s->lastSeen = now;

    if (auto media = UnwrapHmtpMedia(p, n))
    {
        // HR106x media, from the IP of a session only.
        // deviation from hytera_master.py: RYSEN runs such a unit on a direct stanza with the fixed ports
        // 50000/50001/50002. Here its HMTP media shares the P2P port with every other repeater, its ID comes from
        // its Identity line, and it still gets a pair from the pool for DMR/RDAC service it asks for
        if (!s)
        {
            Refused(from.ip, "HMTP media from " + AddrText(from) + " dropped: no session of that IP");
            return;
        }
        s->hmtpMode = true;
        s->hmtpLearned = true;
        s->hmtp = from;
        OnMedia(*s, media->data(), media->size(), from, true, now);
        return;
    }

    const auto command = P2pCommandType(p, n);
    if (command == P2P_REGISTRATION)
    {
        OnRegistration(p, n, from, now);
        return;
    }
    if (command == P2P_DMR_STARTUP || command == P2P_RDAC_STARTUP)
    {
        if (!s)
            m_Ev.Send(EHyteraSocket::P2P, 0, from, Bytes{0x00});
        else
            OnStartup(*s, *command, p, n, now);
        return;
    }
    if (IsP2pPing(p, n))
    {
        if (!s)
        {
            m_Ev.Send(EHyteraSocket::P2P, 0, from, Bytes{0x00});
            return;
        }
        s->p2p = from;
        if (auto reply = BuildPingReply(p, n))
            m_Ev.Send(EHyteraSocket::P2P, s->pair, from, *reply);
        return;
    }
    if (IsP2pAck(p, n))
        return;   // touched above
    m_Ev.Debug("unknown P2P packet from " + AddrText(from) + " len=" + std::to_string(n));
}

void CHyteraMaster::OnRegistration(const uint8_t *p, size_t n, const SAddr &from, Clock now)
{
    // _registration_allowed: the IP here, the ID when it is known
    if (!IpAllowed(from.ip))
    {
        Refused(from.ip, "registration from " + AddrText(from) + " refused: IP not allowed");
        return;
    }
    const auto reply = BuildRegistrationReply(p, n);
    if (!reply)
        return;

    auto it = m_Sessions.find(from.ip);
    SHyteraSession *s = nullptr;
    if (it == m_Sessions.end())
    {
        const auto identity = IdentityOf(m_Cfg, from.ip);
        if (identity && !IdAllowed(identity->id))
        {
            Refused(from.ip, "registration from " + AddrText(from) + " refused: ID " + std::to_string(identity->id) +
                                 " not allowed");
            return;
        }
        const auto pair = FreePair();
        if (!pair)
        {
            // deviation from hytera_proxy.py _allocate: logged once until a pair is free again
            if (!m_PoolFullLogged)
                m_Ev.Debug("registration from " + AddrText(from) + " refused: all " +
                           std::to_string(m_Cfg.maxRepeaters) + " port pairs in use");
            m_PoolFullLogged = true;
            return;
        }
        m_RefusalLogged.erase(from.ip);
        s = NewSession(from.ip, *pair, now);
        ResetSession(*s, now);
    }
    else
    {
        s = it->second.get();
        if (!IsExpectedServiceFollowupRegistration(true, s->ip, from.ip, s->negotiatedAt, now))
            ResetSession(*s, now);
    }
    s->negotiatedAt.reset();
    s->p2p = from;
    s->lastSeen = now;
    if (s->hmtpMode && !s->hmtpLearned)
        s->hmtp = from;
    m_Ev.Send(EHyteraSocket::P2P, s->pair, from, *reply);

    // a configured repeater without RDAC has nothing more to tell
    if (s->configured && !s->rdacOn && !s->announced)
        Announce(*s);
}

SHyteraSession *CHyteraMaster::NewSession(uint32_t ip, unsigned pair, Clock now)
{
    std::unique_ptr<SHyteraSession> s(new SHyteraSession);
    s->ip = ip;
    s->pair = pair;
    s->since = now;
    s->lastSeen = now;
    const auto identity = IdentityOf(m_Cfg, ip);
    s->configured = identity.has_value();
    s->hmtpMode = identity && identity->hmtp;
    s->rdacOn = !identity || (identity->rdac && !identity->hmtp);
    s->voice.reset(new CHyteraVoice());
    ApplyColourCode(*s);
    SHyteraSession *raw = s.get();
    s->pacer.reset(new CHyteraPacer([this, raw](const Bytes &media72) { SendMedia(*raw, media72); }));
    m_Sessions.emplace(ip, std::move(s));
    return raw;
}

// hytera_master.py _register_hytera_peer(reset_session=True) and the reset of hytera_proxy.py _from_client_p2p
void CHyteraMaster::ResetSession(SHyteraSession &s, Clock now)
{
    const bool wasAnnounced = s.announced;
    const uint32_t oldId = s.peerId;
    s.voice->Reset();
    Cut(s.pacer->Reset(), "the repeater is gone");
    s.dmr.reset();
    s.rdac.reset();
    s.hmtp.reset();
    s.hmtpLearned = false;
    s.lastOutbound = {};
    s.data = CHyteraData();
    s.lastDataOut = {};
    s.ForgetLearnedColourCode();
    ApplyColourCode(s);
    s.announced = false;
    s.announcedId = 0;   // the host was told the client is gone: the next announcement is a new one
    s.since = now;
    s.rdacWaitFrom = now;
    m_EarlyMediaLogged.erase(s.ip);   // a new session for the host: logged again
    // deviation from hytera_master.py: a fresh RDAC state, so the transaction counter restarts at its first poll
    // number and no repeater ID of the old session is left (RYSEN resets the step and the metadata only)
    if (s.rdacOn)
    {
        SHyteraSession *raw = &s;
        s.rdacState.reset(new CHyteraRdac([this, raw](const Bytes &b) {
            if (raw->rdac)
                m_Ev.Send(EHyteraSocket::RDAC, raw->pair, *raw->rdac, b);
        }));
    }
    else
        s.rdacState.reset();

    const auto identity = IdentityOf(m_Cfg, s.ip);
    if (s.configured && identity)
    {
        s.peerId = identity->id;
        s.idSince = now;
    }
    else
    {
        s.peerId = 0;
        s.idSince.reset();
    }
    s.voice->SetPeerId(s.peerId);
    if (wasAnnounced)
        m_Ev.Removed(oldId, "re-registered");
}

// hytera_master.py hytera_p2p_received, DMR and RDAC startup
void CHyteraMaster::OnStartup(SHyteraSession &s, uint8_t command, const uint8_t *p, size_t n, Clock now)
{
    const auto reply = BuildStartupReply(p, n);
    if (!reply)
        return;
    s.negotiatedAt = now;
    const EHyteraSocket service = command == P2P_DMR_STARTUP ? EHyteraSocket::DMR : EHyteraSocket::RDAC;
    const auto redirect = BuildServiceRedirect(*reply, HyteraServicePort(m_Cfg.p2pPort, s.pair, service));
    // the RD985 sends the startup from its service source port; the answers belong on the registered P2P endpoint
    m_Ev.Send(EHyteraSocket::P2P, s.pair, s.p2p, *reply);
    if (redirect)
        m_Ev.Send(EHyteraSocket::P2P, s.pair, s.p2p, *redirect);
}

// hytera_master.py _HyteraServiceProtocol, hytera_dmr_received and hytera_rdac_received
void CHyteraMaster::OnService(EHyteraSocket sock, unsigned pair, const uint8_t *p, size_t n, const SAddr &from,
                              Clock now)
{
    SHyteraSession *s = ByPair(pair);
    // deviation from hytera_master.py _HyteraServiceProtocol: only the IP of the session owning the pair gets an
    // answer (RYSEN answers 00 from anyone with 41)
    if (!s || s->ip != from.ip)
    {
        Refused(from.ip, std::string(sock == EHyteraSocket::DMR ? "DMR" : "RDAC") + " packet on pair " +
                             std::to_string(pair) + " from " + AddrText(from) + " dropped: no session of that IP");
        return;
    }
    const bool keepalive = n == 1 && p[0] == 0x00;
    if (sock == EHyteraSocket::DMR && !keepalive)
    {
        // hytera_master.py _hytera_media_received: only translated media moves the endpoint and touches the session
        OnMedia(*s, p, n, from, false, now);
        return;
    }
    s->lastSeen = now;
    if (keepalive)
        m_Ev.Send(sock, pair, from, Bytes{0x41});
    if (sock == EHyteraSocket::DMR)
    {
        s->dmr = from;   // the 00 of a new source port moves the endpoint (NAT rebind)
        return;
    }

    s->rdac = from;
    if (!s->rdacState)
        return;
    const auto event = s->rdacState->Received(p, n, s->rdacOn, s->peerId);
    OnRdacEvent(*s, event, now);
}

void CHyteraMaster::OnRdacEvent(SHyteraSession &s, CHyteraRdac::EEvent e, Clock now)
{
    switch (e)
    {
    case CHyteraRdac::EEvent::ID:
        if (BindId(s, s.rdacState->RepeaterId(), now))
            s.rdacState->AcceptId();
        break;
    case CHyteraRdac::EEvent::IDENTITY:
        // also after an announcement with the ID alone (identity wait): again, now with the metadata
        if (s.peerId)
            Announce(s);
        break;
    default:
        break;
    }
}

// hytera_proxy.py _bind_repeater_id and hytera_master.py _advance_rdac_identification step 3
bool CHyteraMaster::BindId(SHyteraSession &s, uint32_t id, Clock now)
{
    const std::string what = "repeater ID " + std::to_string(id) + " from " + Ipv4Text(s.ip);
    if (s.configured)
    {
        // as hytera_master.py _proxy_control_received against HYTERA_REPEATER_ID
        if (id == s.peerId)
            return true;
        m_Ev.Debug(what + " refused: configured " + std::to_string(s.peerId));
        End(s.ip, "identity mismatch");
        return false;
    }
    if (s.peerId)
    {
        // defensive, not reachable through the public API today: a new RDAC state comes only with a reset, which
        // clears peerId, and the stall restart needs RepeaterId()==0. hytera_proxy.py: a later RDAC payload ID never
        // replaces the bound one
        if (id != s.peerId)
            m_Ev.Debug(what + " ignored: bound to " + std::to_string(s.peerId));
        return true;
    }
    const char *refusal = nullptr;
    if (!IdAllowed(id))
        refusal = "not allowed";
    else if (ByPeerId(id))
        refusal = "duplicate";
    else if (ConfiguredIp(id))
        refusal = "identity mismatch";   // configured for another IP (its own would make the session configured)
    if (refusal)
    {
        m_Ev.Debug(what + " refused: " + refusal);
        End(s.ip, refusal);
        return false;
    }
    s.peerId = id;
    s.idSince = now;
    s.voice->SetPeerId(id);
    return true;
}

void CHyteraMaster::Announce(SHyteraSession &s)
{
    const bool isNew = s.announcedId != s.peerId;
    if (!s.announced)
        s.clientAddr = s.p2p;   // fixed for the life of the announcement
    s.announced = true;
    s.announcedId = s.peerId;
    m_Ev.Registered(s, isNew);
}

// hytera_master.py _hytera_media_received and _dispatch_hytera_dmrd
void CHyteraMaster::OnMedia(SHyteraSession &s, const uint8_t *p, size_t n, const SAddr &from, bool hmtp, Clock now)
{
    // deviation from hytera_master.py _dispatch_hytera_dmrd: checked before the translation, so that no stream opens
    // without the repeater ID, and logged once per session (RYSEN translates first and warns once per master)
    if (!s.announced || s.peerId == 0)
    {
        if (m_EarlyMediaLogged.insert(s.ip).second)
            m_Ev.Debug("media from " + AddrText(from) + " dropped: repeater ID not known yet");
        return;
    }
    LearnColourCode(s, p, n);
    auto t = s.voice->Translate(p, n);
    // deviation from hytera_master.py: data has its own translator; group data is dropped
    const bool data = t.drop == CHyteraVoice::EDrop::DATA && *MediaCallType(p, n) == CALL_PRIVATE;
    if (data)
    {
        t.dmrd = s.data.Translate(p, n, s.peerId, now);
        if (!t.dmrd)
            return;   // a repeated burst
    }
    if (!t.dmrd)
    {
        MediaDropped(t.drop, p, n, from);
        return;
    }
    SDmrd &d = *t.dmrd;
    // _poll_hytera_rssi and _stamp_hytera_rssi: the latest RDAC reading of the slot, when there is one
    if (s.rdacState && !data)
    {
        s.rdacState->PollRssi(now);
        if (const uint8_t rssi = s.rdacState->Rssi(d.slot))
            d.rssi = rssi;
    }
    if (data && !m_Ev.DmrdIn(s, d))
    {
        MediaDropped(t.drop, p, n, from);
        return;
    }
    if (hmtp)
    {
        s.hmtp = from;
        s.p2p = from;   // _touch_hytera_peer(update_p2p_addr=True)
    }
    else
        s.dmr = from;
    s.lastSeen = now;
    if (data)
        return;
    // deviation from hytera_master.py _dispatch_hytera_dmrd: no ACL checks; urfd's gatekeeper and BlockProtocols
    // decide. A private call goes on to the host as with IPSC: the core keeps it for Dial-a-TG control
    m_Ev.DmrdIn(s, d);
}

// deviation from hytera_master.py: RYSEN reads no colour code and sends colour code 1
void CHyteraMaster::LearnColourCode(SHyteraSession &s, const uint8_t *p, size_t n)
{
    const auto cc = InboundColourCode(p, n);
    if (!cc)
        return;
    const auto identity = IdentityOf(m_Cfg, s.ip);
    const std::string line = s.LearnFromField(*cc, identity ? identity->colourCode : std::nullopt, m_Cfg.colourCode,
                                              "repeater " + std::to_string(s.peerId));
    if (s.voice)
        s.voice->SetColourCode(s.colourCode);
    if (!line.empty())
        m_Ev.Info(line);
}

void CHyteraMaster::ApplyColourCode(SHyteraSession &s)
{
    const auto identity = IdentityOf(m_Cfg, s.ip);
    s.ApplyColourSource(identity ? identity->colourCode : std::nullopt, m_Cfg.colourCode);
    if (s.voice)
        s.voice->SetColourCode(s.colourCode);
}

void CHyteraMaster::MediaDropped(CHyteraVoice::EDrop why, const uint8_t *p, size_t n, const SAddr &from)
{
    using EDrop = CHyteraVoice::EDrop;
    switch (why)
    {
    case EDrop::DATA:
    {
        // deviation from hytera_voice.py: group data, and private data that urfd does not carry
        const auto ids = MediaRadioIds(p, n);
        m_Ev.Debug("data dropped: slot " + SlotTypeText(p, n) + " " + TimeslotText(p, n) + " " +
                   (ids ? std::to_string(ids->first) + " -> " + std::to_string(ids->second) : std::string("-")) +
                   " (" + AddrText(from) + ")");
        break;
    }
    case EDrop::BAD_LENGTH:
    case EDrop::UNKNOWN_CALL_TYPE:
    case EDrop::UNKNOWN_SLOT:
    {
        // deviation from hytera_master.py _record_unknown_hytera_media: the fields of unknown_hytera_media_record
        // go to Debug only, no JSONL capture file
        const auto ids = MediaRadioIds(p, n);
        m_Ev.Debug("unknown media: len " + std::to_string(n) + " slot " + SlotTypeText(p, n) + " " +
                   TimeslotText(p, n) + " ids " +
                   (ids ? std::to_string(ids->first) + "/" + std::to_string(ids->second) : std::string("-/-")) + " " +
                   Hex(p, n) + " (" + AddrText(from) + ")");
        break;
    }
    default:
        // deviation from hytera_master.py: wakeup and Hytera sync, duplicates and a terminator without its stream
        // are silent (RYSEN logs the control bursts at debug level)
        break;
    }
}

void CHyteraMaster::OutboundDropped(uint32_t peerId, const char *why)
{
    std::string &last = m_OutboundDropped[peerId];
    if (last == why)
        return;
    last = why;
    m_Ev.Debug("media for repeater " + std::to_string(peerId) + " suppressed: " + why);
}

// hytera_master.py _send_hytera_media. Called by the pacer: it only sends, it never calls the pacer again
void CHyteraMaster::SendMedia(const SHyteraSession &s, const Bytes &media72)
{
    if (s.hmtp)
    {
        if (auto wrapped = WrapHmtpMedia(media72))
            m_Ev.Send(EHyteraSocket::P2P, s.pair, *s.hmtp, *wrapped);
        return;
    }
    if (s.dmr)
        m_Ev.Send(EHyteraSocket::DMR, s.pair, *s.dmr, media72);
}

// hytera_master.py hytera_send_system, without late join (urfd has no such signal) and without REPEAT
void CHyteraMaster::SendDmrd(uint32_t peerId, const SDmrd &d, Clock now)
{
    SHyteraSession *s = ByPeerId(peerId);
    if (!s || !s->announced)
    {
        OutboundDropped(peerId, "repeater is not registered");
        if (IsDataDmrd(d))
            m_Ev.MessageCut(d.streamId, "the repeater is not ready");
        return;
    }
    if (!s->dmr && !s->hmtp)
    {
        OutboundDropped(peerId, "DMR service endpoint has not been negotiated");
        if (IsDataDmrd(d))
            m_Ev.MessageCut(d.streamId, "the repeater is not ready");
        return;
    }
    m_OutboundDropped.erase(peerId);
    if (IsDataDmrd(d))
    {
        SendData(*s, d, now);
        return;
    }
    s->lastOutbound[d.slot == 2 ? 2 : 1] = now;   // any voice DMRD of the slot keeps its call open
    const auto e = s->voice->Encode(d, d.rssi);
    if (!e)
        return;
    if (e->paced)
    {
        s->pacer->Enqueue(e->ts, e->packet, now);
        return;
    }
    const bool start = WireSlotType(e->packet) == SLOT_VOICE_LC_HEADER ||
                       (e->packet[MEDIA_PACKET_TYPE_OFFSET] & PACKET_TYPE_MASK) == PACKET_CALL_START;
    // a replacement stream or an extra header must not dump the 60 ms queue while the repeater is in RF playout
    if (start && s->pacer->IsActive(e->ts))
    {
        // deviation from hytera_master.py: except by data, which has no terminator; the call begins behind it
        if (!s->lastDataOut[e->ts])
            return;
        if (s->pacer->Queued(e->ts))
        {
            s->lastDataOut[e->ts].reset();
            s->pacer->Enqueue(e->ts, e->packet, now);
            return;
        }
    }
    s->lastDataOut[e->ts].reset();
    if (start)
        Cut(s->pacer->ResetSlot(e->ts), "voice on its timeslot");
    s->pacer->SendControl(e->packet);
}

void CHyteraMaster::Cut(const std::vector<uint32_t> &streams, const char *why)
{
    for (const uint32_t stream : streams)
        m_Ev.MessageCut(stream, why);
}

bool CHyteraMaster::IsWaiting(uint32_t streamId) const
{
    for (const auto &kv : m_Sessions)
        if (kv.second->pacer->Waits(streamId))
            return true;
    return false;
}

// deviation from hytera_master.py: the first burst goes at once whatever its type (RYSEN: a preamble or header), the
// others at the cadence of the slot, which stays held until OUTBOUND_GAP_TIMEOUT_S after the last one
void CHyteraMaster::SendData(SHyteraSession &s, const SDmrd &d, Clock now)
{
    const uint8_t ts = d.slot == 2 ? 2 : 1;
    const Bytes packet = s.data.Encode(d, s.colourCode, d.rssi);
    s.lastDataOut[ts] = now;
    if (s.pacer->IsActive(ts) || s.pacer->Queued(ts))
    {
        if (!s.pacer->Enqueue(ts, packet, now, d.streamId))
            m_Ev.MessageCut(d.streamId, "too many messages wait");
        return;
    }
    s.pacer->ResetSlot(ts);
    s.pacer->SendControl(packet);
    s.pacer->MarkActive(ts, now);
}

// hytera_master.py hytera_maintenance_loop
void CHyteraMaster::Maintenance(Clock now)
{
    std::vector<uint32_t> timedOut;
    for (const auto &kv : m_Sessions)
        if (now - kv.second->lastSeen > m_Cfg.keepaliveTimeout)
            timedOut.push_back(kv.first);
    for (uint32_t ip : timedOut)
        End(ip, "timeout");

    for (const auto &kv : m_Sessions)
    {
        SHyteraSession &s = *kv.second;
        // the ID is known but the identity did not come: announced without it
        if (!s.announced && s.peerId && s.idSince && now >= *s.idSince + IDENTITY_WAIT_S)
            Announce(s);
        // deviation from hytera_master.py: an RDAC exchange that has not brought an ID within the wait starts
        // again with the next 00 (RYSEN restarts it only at a new registration)
        if (s.rdacOn && s.rdacState && s.rdacState->RepeaterId() == 0 && now >= s.rdacWaitFrom + IDENTITY_WAIT_S)
        {
            if (s.rdacState->Step() != 0)
                m_Ev.Debug("RDAC exchange of " + Ipv4Text(s.ip) + " stalled at step " +
                           std::to_string(s.rdacState->Step()) + ", restarted");
            s.rdacState->Restart();
            s.rdacWaitFrom = now;
        }
        // deviation from hytera_master.py: RYSEN never ends an outbound call that lost its terminator. After
        // OUTBOUND_GAP_TIMEOUT_S without a DMRD on the slot a synthesized terminator unkeys the repeater at once.
        // The slot of the pacer starts afresh, so that the next call is not taken for this one (no dropped header,
        // its 180 ms start buffer)
        for (uint8_t ts = 1; ts <= 2; ts++)
        {
            if (!s.voice->OutStreamOpen(ts) || now < s.lastOutbound[ts] + OUTBOUND_GAP_TIMEOUT_S)
                continue;
            if (auto term = s.voice->SynthesizeTerm(ts))
            {
                Cut(s.pacer->ResetSlot(ts), "voice on its timeslot");
                s.pacer->SendControl(term->packet);
            }
        }
        s.pacer->Poll(now);
        for (uint8_t ts = 1; ts <= 2; ts++)
            if (s.lastDataOut[ts] && !s.pacer->Queued(ts) && now >= *s.lastDataOut[ts] + OUTBOUND_GAP_TIMEOUT_S)
            {
                s.lastDataOut[ts].reset();
                if (!s.voice->OutStreamOpen(ts))
                    s.pacer->ResetSlot(ts);
            }
    }
}

Clock CHyteraMaster::NextDeadline() const
{
    Clock next = std::numeric_limits<Clock>::infinity();
    for (const auto &kv : m_Sessions)
    {
        const SHyteraSession &s = *kv.second;
        next = std::min(next, s.lastSeen + m_Cfg.keepaliveTimeout);
        if (!s.announced && s.peerId && s.idSince)
            next = std::min(next, *s.idSince + IDENTITY_WAIT_S);
        if (s.rdacOn && s.rdacState && s.rdacState->RepeaterId() == 0)
            next = std::min(next, s.rdacWaitFrom + IDENTITY_WAIT_S);
        for (uint8_t ts = 1; ts <= 2; ts++)
            if (s.voice->OutStreamOpen(ts))
                next = std::min(next, s.lastOutbound[ts] + OUTBOUND_GAP_TIMEOUT_S);
        for (uint8_t ts = 1; ts <= 2; ts++)
            if (s.lastDataOut[ts] && !s.pacer->Queued(ts))
                next = std::min(next, *s.lastDataOut[ts] + OUTBOUND_GAP_TIMEOUT_S);
        next = std::min(next, s.pacer->NextDeadline());
    }
    return next;
}

std::vector<const SHyteraSession *> CHyteraMaster::Sessions() const
{
    std::vector<const SHyteraSession *> out;
    for (const auto &kv : m_Sessions)
        out.push_back(kv.second.get());
    return out;
}

// deviation from hytera_master.py: no counterpart there. Ends one session on request of the host (the admin socket)
bool CHyteraMaster::Drop(uint32_t peerId, const char *why)
{
    SHyteraSession *s = ByPeerId(peerId);
    if (!s)
        return false;
    End(s->ip, why);
    return true;
}

// deviation from hytera_master.py: no counterpart there, RYSEN reads its config once at start. A reload changes the
// allow lists, the timeout and the identities; the P2P port and the pool stay until a restart
void CHyteraMaster::Reconfigure(const SHyteraMasterConfig &cfg)
{
    const SHyteraMasterConfig old = m_Cfg;
    m_Cfg = cfg;
    m_Cfg.p2pPort = old.p2pPort;
    m_Cfg.maxRepeaters = old.maxRepeaters;
    m_RefusalLogged.clear();   // the allow lists may have changed
    std::vector<std::pair<uint32_t, const char *>> ends;
    for (const auto &kv : m_Sessions)
    {
        const SHyteraSession &s = *kv.second;
        if (!SameIdentity(IdentityOf(old, s.ip), IdentityOf(m_Cfg, s.ip)))
            ends.emplace_back(s.ip, "reconfigured");
        else if (!IpAllowed(s.ip) || (s.peerId && !IdAllowed(s.peerId)))
            ends.emplace_back(s.ip, "not allowed");
        else if (!s.configured && s.peerId && ConfiguredIp(s.peerId))
            ends.emplace_back(s.ip, "reconfigured");   // its ID now belongs to another IP
    }
    for (const auto &e : ends)
        End(e.first, e.second);
    // [Hytera] ColourCode or an Identity's CC<n> may have changed
    for (auto &kv : m_Sessions)
        ApplyColourCode(*kv.second);
}

RPT_NS_END
