// IPSC master state machine: registration, keep-alive, peer list and voice routing of the repeaters
//
// Port of RYSEN ipsc_master.py (RYSEN 4af599c, GPLv3), Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>,
// and of the session mapping of ipsc_proxy.py. No urfd types: sockets and urfd are behind CIpscMasterEvents.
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
#include "ipsc/IpscAuth.h"
#include "ipsc/IpscData.h"
#include "ipsc/IpscPeerMeta.h"
#include "ipsc/IpscVoice.h"

RPT_NS_BEGIN

struct SIpscMasterConfig
{
    uint32_t masterId = 0;
    std::optional<std::array<uint8_t, 20>> authKey;   // none: authentication off
    std::set<uint32_t> allowedIds;                    // empty: every ID
    std::set<uint32_t> allowedIps;                    // empty: every IP (host order)
    unsigned keepaliveTimeout = 60;
    unsigned maxRepeaters = 64;   // deviation from ipsc_master.py: MAX_PEERS defaults to 1 there (one master per repeater behind ipsc_proxy.py); this star topology serves many repeaters on one master
    bool tsPreferCallInfo = false;
    bool talkerAlias = true;
    // deviation from ipsc_master.py: [IPSC] ColourCode (before one is learned) and ColourCode<id> (over a learned
    // one); RYSEN sends colour code 1
    uint8_t colourCode = 1;
    std::map<uint32_t, uint8_t> colourCodes;   // by peer ID
};

// deviation from ipsc_master.py: the session's colour code (SColourCodeState: what goes to the repeater, and the
// one learned from the clean fields of its voice); it lives as long as the session, a re-registration keeps it
struct SIpscSession : SColourCodeState
{
    uint32_t peerId = 0;
    SAddr addr;
    uint8_t mode = 0;
    SIpscPeerStatus status;
    Clock lastKa = 0, since = 0;
    std::unique_ptr<CIpscVoice> voice;
    std::unique_ptr<CIpscData> data;
};

class CIpscMasterEvents
{
public:
    virtual ~CIpscMasterEvents() = default;
    virtual void Send(const SAddr &to, const Bytes &signedPacket) = 0;
    virtual void Registered(const SIpscSession &s, bool isNew) = 0;
    virtual void Removed(uint32_t peerId, const char *why) = 0;   // "deregistered", "timeout", "not allowed", "reconfigured"
    // false: a data burst that urfd does not carry
    virtual bool DmrdIn(const SIpscSession &s, const SDmrd &d) = 0;
    // a message, by its stream ID in SendDmrd, that does not go out as a whole. why: a string literal
    virtual void MessageCut(uint32_t streamId, const char *why) = 0;
    virtual void Debug(const std::string &) {}   // dropped packets (XCMP/XNL, data that is not carried, unknown opcodes)
    virtual void Info(const std::string &) {}    // always logged: a learned colour code
};

class CIpscMaster
{
public:
    CIpscMaster(const SIpscMasterConfig &cfg, CIpscMasterEvents &ev);

    void Datagram(const uint8_t *p, size_t n, const SAddr &from, Clock now);   // ipsc_datagramReceived
    void Maintenance(Clock now);                  // ipsc_maintenance_loop and every session's voice Poll
    void SendDmrd(uint32_t peerId, const SDmrd &d, Clock now);                 // urfd -> one repeater
    bool IsWaiting(uint32_t streamId) const;      // bursts of this message still wait to be sent
    Clock NextDeadline() const;                   // +inf when idle
    std::vector<const SIpscSession *> Sessions() const;
    // private data is carried: the master says so to its repeaters
    void SetCarriesData(bool on) { m_CarriesData = on; }
    void Reconfigure(const SIpscMasterConfig &cfg);   // drops sessions that are no longer allowed
    // ends a session (Removed with why); the repeater registers again on its own. False if there is none
    bool Drop(uint32_t peerId, const char *why);

private:
    void OnRegReq(const uint8_t *p, size_t n, const SAddr &from, Clock now);
    void OnAliveReq(const uint8_t *p, size_t n, const SAddr &from, Clock now);
    void OnPeerListReq(const uint8_t *p, size_t n, const SAddr &from);
    void OnDeRegReq(const uint8_t *p, size_t n, const SAddr &from);
    void OnVoice(const uint8_t *p, size_t n, const SAddr &from, bool privateCall);
    void OnData(const uint8_t *p, size_t n, const SAddr &from);
    void PutTsFlags(Bytes &b) const;
    void SendPacket(const SAddr &to, const Bytes &packet);
    void SendPeerList(const SIpscSession &s, const SAddr &to);
    bool Allowed(uint32_t id, uint32_t ip) const;
    // the session's colour code from ColourCode<id>, the learned one or [IPSC] ColourCode, to its voice
    void ApplyColourCode(SIpscSession &s);
    void Remove(uint32_t peerId, const char *why);

    SIpscMasterConfig m_Cfg;
    CIpscMasterEvents &m_Ev;
    bool m_CarriesData = false;
    std::unique_ptr<CIpscAuth> m_Auth;
    std::map<uint32_t, std::unique_ptr<SIpscSession>> m_Sessions;
};

RPT_NS_END
