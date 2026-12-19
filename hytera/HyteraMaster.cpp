// Hytera IP Multi-Site master state machine. Port of RYSEN hytera_master.py (P2P lifecycle) and of the session
// mapping of hytera_proxy.py (RYSEN 4af599c, GPLv3), Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#include "hytera/HyteraMaster.h"

#include <algorithm>
#include <limits>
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

bool SameIdentity(const std::optional<SHyteraIdentity> &a, const std::optional<SHyteraIdentity> &b)
{
    if (!a || !b)
        return !a && !b;
    return a->id == b->id && a->hmtp == b->hmtp && a->rdac == b->rdac;
}

std::string IpText(uint32_t ip)
{
    std::string s = AddrText({ip, 0});
    return s.substr(0, s.rfind(':'));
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
    m_Sessions.erase(it);   // voice, pacer and RDAC state go with it, the pair is free again
    m_PoolFullLogged = false;
    if (announced)
        m_Ev.Removed(peerId, why);
    else
        m_Ev.Debug("session of " + IpText(ip) + " ended: " + why);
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

    if (UnwrapHmtpMedia(p, n))
        return;   // HR106x media, not translated here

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
    s.pacer->Reset();
    s.dmr.reset();
    s.rdac.reset();
    s.hmtp.reset();
    s.hmtpLearned = false;
    s.lastOutbound = {};
    s.announced = false;
    s.announcedId = 0;   // the host was told the client is gone: the next announcement is a new one
    s.since = now;
    s.rdacWaitFrom = now;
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
    s->lastSeen = now;
    const bool keepalive = n == 1 && p[0] == 0x00;
    if (keepalive)
        m_Ev.Send(sock, pair, from, Bytes{0x41});

    if (sock == EHyteraSocket::DMR)
    {
        if (keepalive)
            s->dmr = from;
        return;   // media, not translated here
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
    const std::string what = "repeater ID " + std::to_string(id) + " from " + IpText(s.ip);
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

// hytera_master.py _send_hytera_media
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

void CHyteraMaster::SendDmrd(uint32_t, const SDmrd &, Clock) {}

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
                m_Ev.Debug("RDAC exchange of " + IpText(s.ip) + " stalled at step " +
                           std::to_string(s.rdacState->Step()) + ", restarted");
            s.rdacState->Restart();
            s.rdacWaitFrom = now;
        }
        s.pacer->Poll(now);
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
}

RPT_NS_END
