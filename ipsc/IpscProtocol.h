// The IPSC protocol of urfd: the IPSC master (CIpscMaster) on its UDP socket, its
// repeaters as urfd clients and their DMRD frames as urfd streams (CRepeaterDmrProtocol)
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "core/Ns.h"
#include "core/RepeaterDmr.h"
#include "ipsc/IpscMaster.h"

RPT_NS_BEGIN

#define IPSC_NAME   "IPSC"
#define IPSC_PREFIX "ipsc"

// the keys of [IPSC] in g_Configure
namespace IpscKeys
{
	const std::string enable        = "ipscEnable";
	const std::string port          = "ipscPort";
	const std::string masterid      = "ipscMasterId";
	const std::string authkey       = "ipscAuthKey";
	const std::string requireauth   = "ipscRequireAuth";
	const std::string allowedids    = "ipscAllowedIds";
	const std::string allowedips    = "ipscAllowedIps";
	const std::string katimeout     = "ipscKeepaliveTimeout";
	const std::string maxrepeaters  = "ipscMaxRepeaters";
	const std::string tsprefer      = "ipscTsPreferCallInfo";
	const std::string talkeralias   = "ipscTalkerAlias";     // also read by CRepeaterDmrProtocol
	const std::string dyntimeout    = "ipscDynamicTimeout";  // also read by CRepeaterDmrProtocol
	const std::string fallbackid    = "ipscFallbackDmrId";   // read by CRepeaterDmrProtocol
	const std::string blockprotos   = "ipscBlockProtocols";  // read by CRepeaterDmrProtocol
	const std::string debug         = "ipscDebug";
	const std::string repeater      = "ipscRepeater";        // + <id>: the repeater's static TGs
	const std::string tg            = "ipscTG";              // + <n>: the TG map
	const std::string colourcode    = "ipscColourCode";      // before a repeater's own is learned
	const std::string colourcodes   = "ipscColourCodes";     // ColourCode<id> lines: "<id>=<n>;..."
}

// one repeater for the admin socket
struct SIpscRepeaterInfo
{
	uint32_t id = 0;
	std::string callsign, ip;
	uint16_t port = 0;
	int64_t since = 0, lastKeepalive = 0;	// Unix time
	std::string mode, software, slots, flags, protocol;
	std::string ts1, ts2;	// the slot's modules, static ones first
	unsigned colourCode = 1;	// what goes to the repeater
	std::string colourCodeSource;	// default, learned or configured
};

class CIpscProtocol : public CRepeaterDmrProtocol, public CIpscMasterEvents
{
public:
	CIpscProtocol();

	bool Initialize(const char *type, const EProtocol ptype, const uint16_t port, const bool has_ipv4, const bool has_ipv6) override;
	void Task(void) override;

	// from other threads (reload, admin socket); the task thread does the work
	void Reload(void);
	bool Drop(uint32_t id);	// false: no such repeater
	std::vector<SIpscRepeaterInfo> GetRepeaters(void) const;

protected:
	// urfd -> repeater
	void SendDmrd(const SDmrd &) override;
	bool IsDataWaiting(uint32_t streamId) const override;
	// the IPSC master keeps its repeaters alive itself
	void HandleKeepalives(void) override {}

	// CIpscMasterEvents, in the task thread
	void Send(const SAddr &to, const Bytes &signedPacket) override;
	void Registered(const SIpscSession &s, bool isNew) override;
	void Removed(uint32_t peerId, const char *why) override;
	void MessageCut(uint32_t streamId, const char *why) override { CutPrivateMessage(streamId, why); }
	bool DmrdIn(const SIpscSession &s, const SDmrd &d) override;
	void Debug(const std::string &) override;
	void Info(const std::string &) override;

private:
	static SIpscMasterConfig MasterConfig(void);	// from g_Configure
	static std::string Statics(uint32_t id);	// [IPSC] Repeater<id>
	static Clock Now(void);
	// the repeater's urfd client at this address, its statics applied
	void AddClient(uint32_t id, const SAddr &addr);
	// the reload and the drops other threads left
	void TakeOrders(void);
	// the sessions to end after a call into the master; m_MasterMutex held
	void EndSessions(void);

	mutable std::mutex m_MasterMutex;	// m_Master: the task thread works on it, the admin socket reads it
	std::unique_ptr<CIpscMaster> m_Master;
	std::map<uint32_t, SAddr> m_Clients;	// the address each repeater's urfd client has, task thread only
	std::vector<std::pair<uint32_t, const char *>> m_EndSessions;	// refused, or their address taken: id, why
	std::atomic<bool> m_Debug { false };

	std::mutex m_OrderMutex;
	bool m_ReloadOrder = false;
	std::vector<uint32_t> m_DropOrders;
};

RPT_NS_END
