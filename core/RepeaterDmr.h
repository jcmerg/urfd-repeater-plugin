// DMRD frames of the repeaters to and from urfd streams
//
// The DMRD half of urfd's MMDVM protocol (reflector/DMRMMDVMProtocol.cpp/.h):
// calls in (header, pending call until the first voice, voice, terminator), the
// queue out with talker alias, the slots of a repeater (static, dynamic, owner)
// and the TG map. Login, authentication, users, RPTC/RPTO, keepalives and the
// credential store are the vendor layer's; it hands over DMRD frames
// (DmrdIn) and the repeaters (AddRepeater, RemoveRepeater) and sends what
// SendDmrd gives it. Private calls and the encoding of DMRD frames are urfd's
// CDmrPrivateProtocol.
//
// Ported from urfd's DMRMMDVMProtocol.h:
//  Copyright © 2015 Jean-Luc Deltombe (LX3JL). All rights reserved.
// urfd -- The universal reflector
// Copyright © 2021 Thomas A. Early N7TAE
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Clients.h"
#include "Defines.h"
#include "Timer.h"
#include "DmrPrivate.h"
#include "DVHeaderPacket.h"
#include "DVFramePacket.h"
#include "TGModuleMap.h"

#include "core/Dmrd.h"
#include "core/Ns.h"
#include "core/RepeaterClient.h"

RPT_NS_BEGIN

class CRepeaterDmrProtocol : public CDmrPrivateProtocol
{
public:
	// prefix: of the plugin's keys in g_Configure ("ipsc"), name: for the log,
	// the last heard list and the clients ("IPSC")
	CRepeaterDmrProtocol(const std::string &prefix, const std::string &name);

	// reads <prefix>FallbackDmrId, <prefix>TalkerAlias, <prefix>DynamicTimeout,
	// then the base, <prefix>BlockProtocols and the TG map (<prefix>TG<n>)
	bool Initialize(const char *type, const EProtocol ptype, const uint16_t port, const bool has_ipv4, const bool has_ipv6) override;
	// a reload of the configuration: the keys above and the static TGs
	void ReloadDmrConfig(void);

	// urfd routes the plugin like its DMR protocols: DMR or transcoded streams only
	ECodecType GetCodec(void) const override { return ECodecType::dmr; }

	// vendor -> urfd: a DMRD frame from repeater rptrId at ip. false: a data burst that is no
	// private message urfd takes
	bool DmrdIn(const SDmrd &, const CIp &ip, uint32_t rptrId);
	// a repeater's own ID is no station, nobody answers there; its radios are known
	// from what they sent (Heard)
	std::shared_ptr<CClient> FindStation(const SStationId &, uint8_t &) override { return nullptr; }

	// repeater lifecycle, called by the vendor layer from the protocol's thread.
	// AddRepeater again for a known one updates its address and its statics;
	// nullptr when the gatekeeper refuses it, which leaves a client already there
	// with this id in place (RemoveRepeater it to drop it). A repeater that
	// registers again under another id, or another repeater at the address of
	// one, gets a client of its own: the vendor layer must RemoveRepeater the
	// old id first, or two clients share the address.
	// vendorCallsign: the repeater's own callsign (Hytera RDAC), empty if none; a configured
	// one (<prefix>Callsign<id>) comes before it. Both are taken again on every call, and a
	// client whose callsign changes is replaced (streams closed, slots and Info kept)
	std::shared_ptr<CRepeaterClient> AddRepeater(uint32_t rptrId, const CIp &, const std::string &statics /*"TS1=..;TS2=.."*/,
	                                             const std::string &vendorCallsign = {});
	void RemoveRepeater(uint32_t rptrId);

	// TG management
	CTGModuleMap &GetTGMap() { return m_TGMap; }
	const CTGModuleMap &GetTGMap() const { return m_TGMap; }

protected:
	// urfd -> vendor: one DMRD frame for the repeater d.rptr, none if it is gone. From
	// HandleQueue and TaskDmr, never from inside one of the vendor's calls
	virtual void SendDmrd(const SDmrd &d) = 0;
	// whether bursts of the message with this SDmrd::streamId that SendDmrd got still wait there
	virtual bool IsDataWaiting(uint32_t streamId) const = 0;
	// the vendor layer drops bursts of that message. why: a string literal, for its log line
	void CutPrivateMessage(uint32_t streamId, const char *why);
	void HandleQueue(void) override;	// ported HandleQueue: encodes, then SendDmrd per client
	void CheckDynamicTimeouts(void);
	// what DMRMMDVMProtocol's Task does after the receive, apart from the queue:
	// stream and pending call timeouts, private calls, the link TGs, the TG map's TTLs and
	// CheckDynamicTimeouts, each at its pace; the vendor's Task calls it every round
	void TaskDmr(void);

	// private calls (DmrPrivate.h)
	SSlotOwner *SlotOwner(CClient &, uint8_t slot) const override;
	void SendPrivate(CBuffer &dmrd, CClient &) override;
	std::string LogName(void) const override { return m_Name; }
	std::shared_ptr<CClient> ClientAt(const CIp &) const override;
	bool IsCommand(uint32_t dst) const override;
	// a repeater does not multiply preambles, as MMDVMHost does: as many as came in
	bool TakesAllPreambles(void) const override { return true; }
	bool IsMessageWaiting(uint32_t wireId) const override;
	// what SendPrivate left goes out
	void FlushPrivate(void);

	// texts to a talkgroup, from and to the repeaters on its module
	bool TakesGroupTexts(void) const override { return true; }
	char GroupTextModule(const CClient &, uint8_t slot, uint32_t tg) const override;
	uint32_t GroupTextTG(const CClient &, char module, uint8_t &slot) const override;

	// a DMR radio's GPS Info LC goes to last heard and, with [APRS], to APRS-IS
	bool ReadsDmrGps(void) const override { return true; }

	// the repeater with this id; the caller holds the clients lock (GetClients)
	std::shared_ptr<CRepeaterClient> FindRepeater(CClients *, uint32_t rptrId) const;
	// the callsign of a repeater: the configured one or its own (AddRepeater) if urfd
	// takes it, else from the DMR ID database, else RPT<id>
	CCallsign RepeaterCallsign(uint32_t rptrId) const;
	static CCallsign CallsignFor(uint32_t rptrId, const std::string &ownCallsign);

	// stream helpers
	void OnDvHeaderPacketIn(std::unique_ptr<CDvHeaderPacket> &, const CIp &, uint8_t cmd, uint8_t callType, uint8_t slot, uint32_t sourceTG = 0);

	// frame decoding helpers
	bool IsValidDvHeaderPacket(const SDmrd &, std::unique_ptr<CDvHeaderPacket> &, uint8_t *, uint8_t *, uint8_t *slot);
	static uint16_t DmrdStreamId(const SDmrd &, uint8_t slot);
	bool IsValidDvFramePacket(const CIp &, const SDmrd &, std::unique_ptr<CDvHeaderPacket> &, std::array<std::unique_ptr<CDvFramePacket>, 3> &);
	bool IsValidDvLastFramePacket(const SDmrd &, std::unique_ptr<CDvFramePacket> &);

	// calls waiting for their first voice
	void OpenPendingCall(uint16_t streamId);
	bool DropPendingCall(uint16_t streamId, const CIp &, const char *why);
	void CheckPendingCalls(void);
	// a repeater's slots changed: client_updated to the WebSocket
	static void NotifyNodeUpdated(const CClient &);
	// a call of this repeater waits for its first voice on the slot and module
	bool HasPendingCall(const CIp &, uint8_t slot, char module) const;
	// <prefix>DynamicTimeout
	void LoadDynamicTimeout(bool notify = false);

	// dmr DstId to Module helper
	char DmrDstIdToModule(uint32_t) const override;
	// the same for a group call: a TG the server does not map goes to the module
	// a connected MMDVMClient link booked it on (the admin's dynamic TGs)
	char CallTGToModule(uint32_t) const;
	void UpdateLinkTGs(void);
	uint32_t ModuleToDmrDestId(char) const override;

	// per-client TG and timeslot lookup for outbound DstId
	uint32_t GetClientTGForModule(const CDmrmmdvmClient *client, char mod, uint8_t slot) const;
	// TG remembered for a slot linked with this TG (XLX private calls 4001-4026 -> TG9)
	uint32_t SlotTGForLink(uint32_t tg, uint8_t callType) const;

	// the repeater's options: static TGs per slot (TS1=26363;TS2=262,2625)
	void ApplyOptions(CDmrmmdvmClient *, const std::string &options);
	// the client's slot a packet of this module goes out on now, taking it for the
	// module; 0: not linked, or the slot carries another call (one call per slot)
	uint8_t TakeSlotFor(CDmrmmdvmClient *, char mod) const;
	// the module an unmapped TG on this slot goes to
	char SlotActiveModule(const CDmrmmdvmClient *, uint8_t slot) const;

protected:
	CTimer         m_DynamicCheckTime;
	bool           m_DynamicWaiting = false;	// an expired module waits for a call to end
	CTimer         m_LinkTGsTime;
	std::unordered_map<uint32_t, char> m_LinkTGs;	// TG -> module booked by an MMDVMClient link (UpdateLinkTGs)
	std::set<uint32_t> m_LinkTGsAmbiguous;	// booked on different modules, logged once

	// for queue header caches — keyed by (module, slot)
	struct SCacheKey {
		char module; uint8_t slot;
		bool operator==(const SCacheKey &o) const { return module == o.module && slot == o.slot; }
	};
	struct SCacheKeyHash {
		size_t operator()(const SCacheKey &k) const { return std::hash<char>()(k.module) ^ (std::hash<uint8_t>()(k.slot) << 8); }
	};
	std::unordered_map<SCacheKey, CDmrmmdvmStreamCacheItem, SCacheKeyHash> m_StreamsCache;

	// a group call opens its stream with its first voice that is not all zeros:
	// some devices key up on their own after a TG change, three seconds of
	// zero bytes between header and terminator, which is not a call. The slot
	// follows the TG at the header all the same. Keyed by stream id.
	struct SPendingCall {
		std::unique_ptr<CDvHeaderPacket> header;
		CIp ip;
		uint32_t sourceTG = 0;
		CCallsign my, rpt1, rpt2;
		uint8_t slot = DMR_SLOT2;
		CTimer lastPacket;
		uint32_t zeroFrames = 0;
	};
	std::unordered_map<uint16_t, SPendingCall> m_PendingCalls;

	uint32_t m_DmrdFrom = 0;	// the repeater of the frame DmrdIn has
	// private frames to the repeaters. The vendor layer calls DmrdIn and RemoveRepeater from
	// inside its own work, where SendDmrd must not run: they wait here for FlushPrivate
	std::vector<SDmrd> m_PrivateOut;
	// texts to a talkgroup with bursts at the vendor layer, by SDmrd::streamId: repeater and TG
	std::map<uint32_t, std::pair<uint32_t, uint32_t>> m_GroupTextsOut;

	// the repeaters' configured or own callsigns by id (AddRepeater, RemoveRepeater)
	mutable std::mutex m_OwnMutex;
	std::map<uint32_t, std::string> m_OwnCallsigns;

	// TG mapping
	CTGModuleMap m_TGMap;	// LoadFromConfig(<prefix>, <name>)
	std::string m_Prefix, m_Name;	// "ipsc", "IPSC"

	// config data, a reload sets them from another thread
	std::atomic<unsigned> m_DefaultId { 0 };	// <prefix>FallbackDmrId
	std::atomic<bool> m_TalkerAlias { true };	// <prefix>TalkerAlias
	std::atomic<unsigned> m_DynamicTimeout { 60 * DMRMMDVM_DYNAMIC_TIMEOUT };	// seconds, <prefix>DynamicTimeout (minutes)
};

RPT_NS_END
