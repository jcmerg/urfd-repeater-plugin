// Hytera IP Multi-Site master state machine: sessions, P2P registration and service redirect, port pairs, RDAC
// identity binding, keepalive watchdog, voice both ways (DMR socket or HMTP) and live RSSI of many repeaters on one
// P2P socket
//
// Port of RYSEN hytera_master.py (P2P lifecycle and media) and of the session mapping of hytera_proxy.py
// (RYSEN 4af599c, GPLv3), Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>.
// No urfd types: sockets and urfd are behind CHyteraMasterEvents.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "core/ColourCode.h"
#include "core/Dmrd.h"
#include "core/Ns.h"
#include "hytera/HyteraConst.h"
#include "hytera/HyteraPacer.h"
#include "hytera/HyteraRdac.h"
#include "hytera/HyteraData.h"
#include "hytera/HyteraVoice.h"
#include "hytera/HyteraWire.h"

RPT_NS_BEGIN

// [Hytera] Identity<id>: a repeater whose ID is fixed by its IP
struct SHyteraIdentity
{
    uint32_t id = 0;
    bool hmtp = false;   // media on the P2P socket (HR106x), no RDAC
    bool rdac = true;    // run the RDAC identity exchange (metadata, RSSI)
    std::optional<uint8_t> colourCode;   // CC<n>: the repeater's DMR colour code, over a learned one
};

// where a session's colour code comes from: [Hytera] ColourCode, learned from the repeater, its Identity's CC<n>
// (core/ColourCode, ColourSourceText there)
using EHyteraColourSource = EColourSource;

struct SHyteraMasterConfig
{
    uint16_t p2pPort = DEFAULT_P2P_PORT;
    unsigned maxRepeaters = 16;                            // port pairs
    std::set<uint32_t> allowedIds, allowedIps;             // empty: all; IPs in host order
    std::map<uint32_t /*ip*/, SHyteraIdentity> identities;
    unsigned keepaliveTimeout = 60;
    uint8_t colourCode = 1;                                // [Hytera] ColourCode: before one is learned
};

// deviation from hytera_master.py: the DMR colour code of what goes to the repeater (RYSEN sends colour code 1),
// and the one its media carries, learned from FEC-clean slot types and EMBs; reset with the session
// (SColourCodeState: colourCode, colourSource, learnedColourCode, pendingColourCode, mismatchLogged)
struct SHyteraSession : SColourCodeState
{
    uint32_t ip = 0;               // the key: the P2P host (hytera_proxy.py _session_for_host)
    unsigned pair = 0;             // DMR port p2pPort+1+2*pair, RDAC p2pPort+2+2*pair
    SAddr p2p, clientAddr;         // clientAddr: p2p when announced, urfd's address of the client
    std::optional<SAddr> dmr, rdac, hmtp;
    bool hmtpMode = false, hmtpLearned = false, configured = false, rdacOn = true;
    uint32_t peerId = 0;
    bool announced = false;
    uint32_t announcedId = 0;      // the last peer ID announced on this session, 0 = none
    Clock since = 0, lastSeen = 0;
    std::optional<Clock> negotiatedAt, idSince;
    Clock rdacWaitFrom = 0;        // registration or the last restart of a stalled RDAC exchange
    std::unique_ptr<CHyteraRdac> rdacState;   // null without RDAC
    std::unique_ptr<CHyteraVoice> voice;
    CHyteraData data;
    std::unique_ptr<CHyteraPacer> pacer;
    std::array<Clock, 3> lastOutbound{};      // of voice, by ts
    std::array<std::optional<Clock>, 3> lastDataOut{};   // of data, while the slot is held for it
};

class CHyteraMasterEvents
{
public:
    virtual ~CHyteraMasterEvents() = default;
    // pair: the session's pair; for P2P without a session 0
    virtual void Send(EHyteraSocket s, unsigned pair, const SAddr &to, const Bytes &packet) = 0;
    // ID known, identity there or waited for; isNew false: the same client again, with the RDAC identity that came
    // after an announcement with the ID alone
    virtual void Registered(const SHyteraSession &s, bool isNew) = 0;
    // announced sessions only: "re-registered", "timeout", "not allowed", "duplicate", "identity mismatch",
    // "reconfigured" or the reason given to Drop
    virtual void Removed(uint32_t peerId, const char *why) = 0;
    // false: a data burst that urfd does not carry
    virtual bool DmrdIn(const SHyteraSession &s, const SDmrd &d) = 0;
    // a message, by its stream ID in SendDmrd, that does not go out as a whole. why: a string literal
    virtual void MessageCut(uint32_t streamId, const char *why) = 0;
    virtual void Debug(const std::string &) {}
    virtual void Info(const std::string &) {}   // always logged: a learned colour code
};

class CHyteraMaster
{
public:
    CHyteraMaster(const SHyteraMasterConfig &cfg, CHyteraMasterEvents &ev);

    // one datagram on the P2P socket or on the DMR or RDAC socket of pair "pair" (ignored for P2P)
    void Datagram(EHyteraSocket s, unsigned pair, const uint8_t *p, size_t n, const SAddr &from, Clock now);
    void Maintenance(Clock now);       // watchdog, identity wait, stalled RDAC, outbound gap, pacers
    // one DMRD for the repeater peerId only
    void SendDmrd(uint32_t peerId, const SDmrd &d, Clock now);
    bool IsWaiting(uint32_t streamId) const;   // bursts of this message still wait to be sent
    Clock NextDeadline() const;        // +inf when idle
    std::vector<const SHyteraSession *> Sessions() const;
    // allow lists, timeout, identities; the port and the pool need a restart. A session whose IP gains, loses or
    // changes its Identity ends ("reconfigured")
    void Reconfigure(const SHyteraMasterConfig &cfg);
    // ends a session (Removed with why when announced); the repeater registers again on its own. False if none
    bool Drop(uint32_t peerId, const char *why);

private:
    void OnP2p(const uint8_t *p, size_t n, const SAddr &from, Clock now);
    void OnRegistration(const uint8_t *p, size_t n, const SAddr &from, Clock now);
    void OnStartup(SHyteraSession &s, uint8_t command, const uint8_t *p, size_t n, Clock now);
    void OnService(EHyteraSocket sock, unsigned pair, const uint8_t *p, size_t n, const SAddr &from, Clock now);
    void OnRdacEvent(SHyteraSession &s, CHyteraRdac::EEvent e, Clock now);
    // one media body from the DMR socket of the session's pair, or from HMTP on P2P
    void OnMedia(SHyteraSession &s, const uint8_t *p, size_t n, const SAddr &from, bool hmtp, Clock now);
    void MediaDropped(CHyteraVoice::EDrop why, const uint8_t *p, size_t n, const SAddr &from);
    void OutboundDropped(uint32_t peerId, const char *why);   // a Debug line when the reason changes
    // the colour code of a media packet of the session, if it carries one cleanly; Info on a change
    void LearnColourCode(SHyteraSession &s, const uint8_t *p, size_t n);
    // the session's colour code from its Identity's CC<n>, the learned one or [Hytera] ColourCode, to its voice
    void ApplyColourCode(SHyteraSession &s);
    bool BindId(SHyteraSession &s, uint32_t id, Clock now);   // false: the session ended
    SHyteraSession *NewSession(uint32_t ip, unsigned pair, Clock now);
    void ResetSession(SHyteraSession &s, Clock now);
    void Announce(SHyteraSession &s);
    void SendData(SHyteraSession &s, const SDmrd &d, Clock now);
    void Cut(const std::vector<uint32_t> &streams, const char *why);   // MessageCut for each
    void SendMedia(const SHyteraSession &s, const Bytes &media72);
    void End(uint32_t ip, const char *why);
    void Refused(uint32_t ip, const std::string &line);   // a Debug line, once per source IP
    std::optional<unsigned> FreePair() const;
    SHyteraSession *ByPair(unsigned pair);
    SHyteraSession *ByPeerId(uint32_t peerId);
    // the IP an Identity binds this ID to, nullopt if none does
    std::optional<uint32_t> ConfiguredIp(uint32_t id) const;
    bool IpAllowed(uint32_t ip) const;
    bool IdAllowed(uint32_t id) const;

    SHyteraMasterConfig m_Cfg;
    CHyteraMasterEvents &m_Ev;
    std::map<uint32_t, std::unique_ptr<SHyteraSession>> m_Sessions;   // by IP
    bool m_PoolFullLogged = false;
    static constexpr size_t MAX_REFUSAL_LOGGED = 1024;   // bound for spoofed sources; full: forgotten, logged again
    std::set<uint32_t> m_RefusalLogged;                  // source IPs whose refusal was logged
    std::set<uint32_t> m_EarlyMediaLogged;               // session IPs whose media before the ID was logged
    std::map<uint32_t, std::string> m_OutboundDropped;   // by peer ID: the last reason outbound media was dropped
};

RPT_NS_END
