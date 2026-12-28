// The Hytera protocol of urfd: the Hytera IP Multi-Site master (CHyteraMaster) on its P2P socket and one DMR/RDAC
// socket pair per repeater, its repeaters as urfd clients and their media as urfd streams (CRepeaterDmrProtocol)
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "UDPSocket.h"

#include "core/Ns.h"
#include "core/RepeaterDmr.h"
#include "hytera/HyteraMaster.h"

RPT_NS_BEGIN

#define HYTERA_NAME   "Hytera"
#define HYTERA_PREFIX "hytera"

// the keys of [Hytera] in g_Configure
namespace HyteraKeys
{
	const std::string enable        = "hyteraEnable";
	const std::string port          = "hyteraPort";
	const std::string maxrepeaters  = "hyteraMaxRepeaters";
	const std::string identities    = "hyteraIdentities";     // the Identity<id> lines (IdentitiesText)
	const std::string allowedids    = "hyteraAllowedIds";
	const std::string allowedips    = "hyteraAllowedIps";
	const std::string katimeout     = "hyteraKeepaliveTimeout";
	const std::string colourcode    = "hyteraColourCode";     // before a repeater's own is learned
	const std::string talkeralias   = "hyteraTalkerAlias";    // read by CRepeaterDmrProtocol
	const std::string dyntimeout    = "hyteraDynamicTimeout"; // read by CRepeaterDmrProtocol
	const std::string fallbackid    = "hyteraFallbackDmrId";  // read by CRepeaterDmrProtocol
	const std::string blockprotos   = "hyteraBlockProtocols"; // read by CRepeaterDmrProtocol
	const std::string debug         = "hyteraDebug";
	const std::string repeater      = "hyteraRepeater";       // + <id>: the repeater's static TGs
	const std::string tg            = "hyteraTG";             // + <n>: the TG map
}

// one repeater for the admin socket
struct SHyteraRepeaterInfo
{
	uint32_t id = 0;
	std::string callsign, ip;
	uint16_t p2pPort = 0, dmrPort = 0, rdacPort = 0;	// the master's DMR and RDAC port of the repeater's pair; p2pPort the repeater's own
	int64_t since = 0, lastKeepalive = 0;	// Unix time
	std::string mode;	// P2P or HMTP
	std::string model, hardware, firmware, serial, rdacCallsign;	// RDAC, empty when unknown
	std::string txMhz, rxMhz;	// "438.500", empty when unknown
	std::string rssiTs1, rssiTs2;	// "-71 dBm", empty when unknown
	std::string ts1, ts2;	// the slot's modules, static ones first
	unsigned colourCode = 1;	// what goes to the repeater
	std::string colourCodeSource;	// default, learned or configured
};

class CHyteraProtocol : public CRepeaterDmrProtocol, public CHyteraMasterEvents
{
public:
	CHyteraProtocol();

	// the P2P socket on port, then the DMR and RDAC socket of every pair
	bool Initialize(const char *type, const EProtocol ptype, const uint16_t port, const bool has_ipv4, const bool has_ipv6) override;
	void Close(void) override;
	void Task(void) override;

	// from other threads (reload, admin socket); the task thread does the work
	void Reload(void);
	bool Drop(uint32_t id);	// false: no such repeater
	std::vector<SHyteraRepeaterInfo> GetRepeaters(void) const;

protected:
	// urfd -> repeater
	void SendDmrd(const SDmrd &) override;
	bool IsDataWaiting(uint32_t streamId) const override;
	// the Hytera master keeps its repeaters alive itself
	void HandleKeepalives(void) override {}

	// CHyteraMasterEvents, in the task thread with m_MasterMutex held
	void Send(EHyteraSocket s, unsigned pair, const SAddr &to, const Bytes &packet) override;
	void Registered(const SHyteraSession &s, bool isNew) override;
	void Removed(uint32_t peerId, const char *why) override;
	void MessageCut(uint32_t streamId, const char *why) override { CutPrivateMessage(streamId, why); }
	bool DmrdIn(const SHyteraSession &s, const SDmrd &d) override;
	void Debug(const std::string &) override;
	void Info(const std::string &) override;

private:
	static SHyteraMasterConfig MasterConfig(void);	// from g_Configure
	static std::string Statics(uint32_t id);	// [Hytera] Repeater<id>
	// the repeater's urfd client at its announced address, with its statics and its last known RDAC callsign
	void AddClient(uint32_t id);
	// the reload and the drops other threads left
	void TakeOrders(void);
	// the sessions to end after a call into the master; m_MasterMutex held
	void EndSessions(void);
	// the socket of a service of a pair, nullptr for none
	const CUdpSocket *Socket(EHyteraSocket s, unsigned pair) const;

	// the P2P port; set in Initialize, fixed across reloads
	uint16_t m_Port = 0;
	// the DMR and RDAC socket of each pair; opened in Initialize, read by the task thread alone
	std::vector<std::array<std::unique_ptr<CUdpSocket>, 2>> m_Service;

	mutable std::mutex m_MasterMutex;	// m_Master: the task thread works on it, the admin socket reads it
	std::unique_ptr<CHyteraMaster> m_Master;
	// task thread only: the address of each repeater's urfd client, and its last known RDAC callsign
	std::map<uint32_t, SAddr> m_Clients;
	std::map<uint32_t, std::string> m_Callsigns;
	std::vector<std::pair<uint32_t, const char *>> m_EndSessions;	// refused: id, why
	std::atomic<bool> m_Debug { false };

	std::mutex m_OrderMutex;
	bool m_ReloadOrder = false;
	std::vector<uint32_t> m_DropOrders;
};

RPT_NS_END
