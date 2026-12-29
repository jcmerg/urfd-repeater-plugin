// DMRD frames of the repeaters to and from urfd streams
//
// Ported from urfd's reflector/DMRMMDVMProtocol.cpp (the DMRD half), with
// EProtocol::dmrmmdvm replaced by GetProtocolType(), the [MMDVM] keys by the
// plugin's own (<prefix>...) and "MMDVM" in the log by the plugin's name.
// Frames come as SDmrd from the vendor layer instead of a socket buffer and
// go back to it through SendDmrd.
//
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

#include <arpa/inet.h>
#include <string.h>
#include <algorithm>
#include <cctype>
#include <iostream>
#include <mutex>
#include <sstream>

#include "Global.h"
#include "YSFDefines.h"
#include "MMDVMClientProtocol.h"
#include "Notifier.h"
#include "Utils.h"

#include "core/RepeaterCallsign.h"
#include "core/DataBurst.h"
#include "core/RepeaterDmr.h"
#include "core/RepeaterHost.h"

RPT_NS_BEGIN

////////////////////////////////////////////////////////////////////////////////////////
// define

#define CMD_NONE        0
#define CMD_LINK        1
#define CMD_UNLINK      2

////////////////////////////////////////////////////////////////////////////////////////
// constants

static const uint8_t g_DmrSyncBSData[]     = { 0x0D,0xFF,0x57,0xD7,0x5D,0xF5,0xD0 };
static const uint8_t g_DmrSyncMSData[]     = { 0x0D,0x5D,0x7F,0x77,0xFD,0x75,0x70 };


////////////////////////////////////////////////////////////////////////////////////////
// operation

CRepeaterDmrProtocol::CRepeaterDmrProtocol(const std::string &prefix, const std::string &name)
	: m_Prefix(prefix)
	, m_Name(name)
{
}

bool CRepeaterDmrProtocol::Initialize(const char *type, const EProtocol ptype, const uint16_t port, const bool has_ipv4, const bool has_ipv6)
{
	ReloadDmrConfig();
	// base class
	if (! CProtocol::Initialize(type, ptype, port, has_ipv4, has_ipv6))
		return false;

	ParseBlockProtocols(m_Prefix + "BlockProtocols", m_Name);
	SaveBlockDefaults();

	// load TG mappings
	m_TGMap.LoadFromConfig(m_Prefix, m_Name);

	// done
	return true;
}

// deviation from DMRMMDVMProtocol.cpp: its Initialize reads FallbackDmrId once
// and has no talker alias switch; here both are read with a reload as well
void CRepeaterDmrProtocol::ReloadDmrConfig(void)
{
	const std::string fallback = m_Prefix + "FallbackDmrId", alias = m_Prefix + "TalkerAlias";
	// optional, 0 or left out drops callers without a DMR ID
	m_DefaultId = g_Configure.Contains(fallback) ? g_Configure.GetUnsigned(fallback) : 0;
	// the talker alias in the outbound embedded LC, as for hotspots; on by default
	m_TalkerAlias = !g_Configure.Contains(alias) || g_Configure.GetBoolean(alias);
	// before Initialize: the map is loaded there
	const bool running = (GetProtocolType() != EProtocol::none);
	LoadDynamicTimeout(running);
	if ( running )
		m_TGMap.ReloadStaticFromConfig(m_Prefix, m_Name);
}

// deviation from DMRMMDVMProtocol.cpp: the part of its Task after the receive,
// apart from HandleQueue and the keepalives, for the vendor's Task
void CRepeaterDmrProtocol::TaskDmr(void)
{
	// handle end of streaming timeout
	CheckStreamsTimeout();
	CheckPendingCalls();
	CheckPrivate();
	FlushPrivate();
	for ( auto it = m_GroupTextsOut.begin(); it != m_GroupTextsOut.end(); )
		it = IsDataWaiting(it->first) ? std::next(it) : m_GroupTextsOut.erase(it);
	// the TGs booked for the MMDVMClient links, every second
	if ( m_LinkTGsTime.time() >= 1.0 )
	{
		UpdateLinkTGs();
		m_LinkTGsTime.start();
	}
	// every second, every 100 ms while an expired module waits for the end of a
	// call going out (the pause before the next one may be short)
	if ( m_DynamicCheckTime.time() >= (m_DynamicWaiting ? 0.1 : 1.0) )
	{
		// the admin's dynamic TGs (their TTL) and the repeaters' dynamic modules
		m_TGMap.PurgeExpired();
		CheckDynamicTimeouts();
		m_DynamicCheckTime.start();
	}
}

////////////////////////////////////////////////////////////////////////////////////////
// the vendor layer

// DMRMMDVMProtocol's Task, its DMRD branches
bool CRepeaterDmrProtocol::DmrdIn(const SDmrd &d, const CIp &Ip, uint32_t rptrId)
{
	// deviation from DMRMMDVMProtocol.cpp: a frame of a repeater that is not
	// (or no longer) a client at this address is dropped here; MMDVM checks the
	// client in each branch alone
	bool known;
	{
		auto client = FindRepeater(g_Reflector.GetClients(), rptrId);
		known = client && (client->GetIp() == Ip);
		g_Reflector.ReleaseClients();
	}
	if ( !known )
		return false;

	std::unique_ptr<CDvHeaderPacket>  Header;
	std::unique_ptr<CDvFramePacket>   LastFrame;
	std::array<std::unique_ptr<CDvFramePacket>, 3> Frames;
	uint8_t Cmd, CallType, Slot;

	auto raw = BuildDmrd(d);
	CBuffer Buffer;
	Buffer.Set(raw.data(), raw.size());
	m_DmrdFrom = rptrId;
	RefreshOwnCall(Buffer, Ip);
	// crack the frame
	if ( OnPrivatePacketIn(Buffer, Ip) )
	{
		// done
	}
	else if ( IsDataDmrd(d) )
	{
		return false;
	}
	else if ( IsValidDvFramePacket(Ip, d, Header, Frames) )
	{
		// none while the call waits for its first voice
		for ( int i = 0; i < 3; i++ )
		{
			if ( Frames.at(i) )
				OnDvFramePacketIn(Frames.at(i), &Ip);
		}
	}
	else if ( IsValidDvHeaderPacket(d, Header, &Cmd, &CallType, &Slot) )
	{
		// callsign muted?
		if ( g_GateKeeper.MayTransmit(Header->GetMyCallsign(), Ip, GetProtocolType()) )
		{
			// source TG of the DMRD frame
			OnDvHeaderPacketIn(Header, Ip, Cmd, CallType, Slot, d.dst);
		}
	}
	else if ( IsValidDvLastFramePacket(d, LastFrame) )
	{
		if ( ! DropPendingCall(LastFrame->GetStreamId(), Ip, "ended") )
			OnDvFramePacketIn(LastFrame, &Ip);
	}
	return true;
}

std::shared_ptr<CRepeaterClient> CRepeaterDmrProtocol::FindRepeater(CClients *clients, uint32_t rptrId) const
{
	for ( const auto &client : clients->OfProtocol(GetProtocolType()) )
	{
		auto rpt = std::static_pointer_cast<CRepeaterClient>(client);
		if ( rpt->GetRptrId() == rptrId )
			return rpt;
	}
	return nullptr;
}

CCallsign CRepeaterDmrProtocol::RepeaterCallsign(uint32_t rptrId) const
{
	std::string own;
	{
		std::lock_guard<std::mutex> lock(m_OwnMutex);
		const auto it = m_OwnCallsigns.find(rptrId);
		if ( it != m_OwnCallsigns.end() )
			own = it->second;
	}
	return CallsignFor(rptrId, own);
}

CCallsign CRepeaterDmrProtocol::CallsignFor(uint32_t rptrId, const std::string &ownCallsign)
{
	// deviation from DMRMMDVMProtocol.cpp: the configured callsign or the repeater's own (Hytera RDAC)
	// comes first, as long as urfd takes it as it is
	if ( const auto own = RepeaterCallsignFromVendor(ownCallsign) )
	{
		CCallsign cs;
		cs.SetCallsign(*own, false);
		cs.SetDmrid(rptrId, false);
		if ( cs.IsValid() )
			return cs;
	}
	// as a hotspot's login: the DMR ID database, the base of an extended id
	CCallsign cs;
	cs.SetDmrid(rptrId, true);
	if ( !cs.IsValid() && rptrId > 9999999 )
		cs.SetDmrid(rptrId / 100, true);
	if ( cs.IsValid() )
		return cs;
	// a repeater id is rarely in it: a valid callsign of its own (RepeaterCallsignText)
	static_assert(REPEATER_CALLSIGN_MAX == CALLSIGN_LEN - 1, "urfd keeps CALLSIGN_LEN-1 characters of a callsign");
	const std::string text = RepeaterCallsignText(rptrId);
	CCallsign fallback;
	fallback.SetCallsign(text, false);
	fallback.SetDmrid(rptrId, false);
	return fallback;
}

// deviation from DMRMMDVMProtocol.cpp: the login (RPTL/RPTK, auth) and the
// options (RPTO) of a hotspot are the vendor layer's; what they do to urfd,
// the gatekeeper, the client (a stale one at another address replaced, its
// slots kept) and its static TGs, is done here. The configured callsign and the
// repeater's own are taken on every call; a client whose callsign changes is replaced as well
std::shared_ptr<CRepeaterClient> CRepeaterDmrProtocol::AddRepeater(uint32_t rptrId, const CIp &Ip, const std::string &statics, const std::string &vendorCallsign)
{
	const std::string configured = ConfigString(m_Prefix + "Callsign" + std::to_string(rptrId));
	const std::string own = configured.empty() ? vendorCallsign : configured;
	const CCallsign Callsign = CallsignFor(rptrId, own);
	if ( !g_GateKeeper.MayLink(Callsign, Ip, GetProtocolType()) )
		return nullptr;
	{
		// what RepeaterCallsign gives from now on, for the client below and the headers
		std::lock_guard<std::mutex> lock(m_OwnMutex);
		if ( own.empty() )
			m_OwnCallsigns.erase(rptrId);
		else
			m_OwnCallsigns[rptrId] = own;
	}

	// a talking client is a master and can't be removed: end its stream first
	std::shared_ptr<CRepeaterClient> stale;
	{
		auto old = FindRepeater(g_Reflector.GetClients(), rptrId);
		if ( old && !(old->GetIp() == Ip && old->GetCallsign().HasSameCallsign(Callsign)) )
			stale = old;
		g_Reflector.ReleaseClients();
	}
	if ( stale )
	{
		const CIp staleIp = stale->GetIp();
		EndPrivateCalls(*stale, "the repeater logged in again");
		CloseStreamsOf(staleIp);
		for ( auto it = m_PendingCalls.begin(); it != m_PendingCalls.end(); )
			it = (it->second.ip == staleIp) ? m_PendingCalls.erase(it) : std::next(it);
	}

	CClients *clients = g_Reflector.GetClients();
	auto client = FindRepeater(clients, rptrId);
	if ( client && client->GetIp() == Ip && client->GetCallsign().HasSameCallsign(Callsign) )
	{
		client->Alive();
	}
	else
	{
		std::cout << m_Name << ": login " << Callsign << " (" << rptrId << ") at " << Ip << std::endl;
		auto newClient = std::make_shared<CRepeaterClient>(Callsign, Ip, GetProtocolType(), m_Name.c_str(), rptrId);
		newClient->SetDynamicTimeout(m_DynamicTimeout);
		if ( client )
		{
			if ( client->GetIp() == Ip )
				std::cout << m_Name << ": replacing " << client->GetCallsign() << " at " << Ip << ", its callsign is " << Callsign << " now" << std::endl;
			else
				std::cout << m_Name << ": replacing stale " << client->GetCallsign() << " at " << client->GetIp() << " with " << Ip << std::endl;
			newClient->CopySlots(*client);
			newClient->Info = client->Info;
			clients->RemoveClient(client);
		}
		clients->AddClient(newClient);
		client = newClient;
	}
	ApplyOptions(client.get(), statics);
	g_Reflector.ReleaseClients();
	return client;
}

void CRepeaterDmrProtocol::RemoveRepeater(uint32_t rptrId)
{
	{
		std::lock_guard<std::mutex> lock(m_OwnMutex);
		m_OwnCallsigns.erase(rptrId);
	}
	const auto gone = FindRepeater(g_Reflector.GetClients(), rptrId);
	g_Reflector.ReleaseClients();
	if ( !gone )
		return;
	const CIp Ip = gone->GetIp();
	// a talking client is a master and can't be removed: end its stream first
	EndPrivateCalls(*gone, "the repeater is gone");
	CloseStreamsOf(Ip);
	for ( auto it = m_PendingCalls.begin(); it != m_PendingCalls.end(); )
		it = (it->second.ip == Ip) ? m_PendingCalls.erase(it) : std::next(it);

	CClients *clients = g_Reflector.GetClients();
	if ( auto client = FindRepeater(clients, rptrId) )
		clients->RemoveClient(client);
	g_Reflector.ReleaseClients();
}

////////////////////////////////////////////////////////////////////////////////////////
// streams helpers

void CRepeaterDmrProtocol::OnDvHeaderPacketIn(std::unique_ptr<CDvHeaderPacket> &Header, const CIp &Ip, uint8_t cmd, uint8_t CallType, uint8_t slot, uint32_t sourceTG)
{
	bool lastheard = false;

	// find the stream
	auto stream = GetStream(Header->GetStreamId(), &Ip);	// a repeated header of its own stream
	auto pending = m_PendingCalls.find(Header->GetStreamId());
	if ( stream )
	{
		// stream already open: a repeated header, nothing to do (it does not keep
		// the stream alive, the voice does)
	}
	else if ( pending != m_PendingCalls.end() && pending->second.ip == Ip )
	{
		// header repeated while the call waits for its first voice
		pending->second.lastPacket.start();
	}
	else
	{
		CCallsign my(Header->GetMyCallsign());
		CCallsign rpt1(Header->GetRpt1Callsign());
		CCallsign rpt2(Header->GetRpt2Callsign());
		if (slot < DMR_SLOT1 || slot > DMR_SLOT2) slot = DMR_SLOT2;
		// the TG this slot answers on, TG9 for XLX style links
		const uint32_t slotTG = SlotTGForLink(sourceTG, CallType);
		// no stream open yet, open a new one
		// firstfind this client
		std::shared_ptr<CClient>client = g_Reflector.GetClients()->FindClient(Ip, GetProtocolType());
		if ( client )
		{
			auto *mmdvm = static_cast<CDmrmmdvmClient*>(client.get());
			Heard(*Header, *mmdvm, slot);
			char targetMod = rpt2.GetCSModule();
			bool closedTarget = false;	// the dialled module is closed to the plugin
			bool slotsChanged = false;	// a dynamic module linked or dropped
			const auto &cs = client->GetCallsign();
			auto may = CAccess::EAnswer::yes;

			if ( cmd == CMD_UNLINK )
			{
				// TG 4000 drops the slot's dynamic module, the static ones stay
				const char dyn = mmdvm->GetSlotDynamic(slot);
				if ( dyn != ' ' )
				{
					std::cout << m_Name << ": " << cs << " TS" << (int)slot << " unlinking from module " << dyn << std::endl;
					mmdvm->ClearSlotDynamic(slot);
					slotsChanged = true;
				}
				targetMod = ' ';
			}
			else if ( targetMod != ' ' && g_Reflector.IsValidModule(targetMod) && !g_Reflector.IsModuleOpenTo(targetMod, GetProtocolType()) )
			{
				// a module closed to the plugin ([Modules] Protocols<M>) drops the call, it
				// does not go out on the slot's module instead
				closedTarget = true;
				g_Reflector.MayLinkModule(targetMod, GetProtocolType());	// logs the refusal
			}
			else if ( targetMod != ' ' && g_Reflector.IsValidModule(targetMod) && CAccess::EAnswer::yes != (may = g_Access.MayListen(cs, GetProtocolType(), targetMod, Ip, true, mmdvm)) )
			{
				// the same for one the repeater may not listen on ([Access])
				closedTarget = true;
				if ( CAccess::IsUndecided(may) )
					client->DropStream(Header->GetStreamId());
			}
			else if ( targetMod != ' ' )
			{
				const uint8_t onSlot = mmdvm->SlotOfModule(targetMod);
				if ( onSlot == slot || (onSlot != 0 && mmdvm->GetSlotDynamic(onSlot) != targetMod) )
				{
					// linked already (a static module of the other slot stays there,
					// its calls come back on that slot); a call on another TG of the
					// module, or on TG9 after an XLX link, is answered on that TG
					if ( slotTG != 0 && onSlot == slot && slotTG != mmdvm->GetSlotTG(slot, targetMod) )
						mmdvm->SetSlotTG(slot, targetMod, slotTG);
				}
				else if ( g_Reflector.MayLinkModule(targetMod, GetProtocolType()) )
				{
					// the slot's dynamic module, taken from the other slot if it was there
					if ( onSlot != 0 )
						mmdvm->ClearSlotDynamic(onSlot);
					const char dyn = mmdvm->GetSlotDynamic(slot);
					std::cout << m_Name << ": " << cs << " TS" << (int)slot << ((dyn == ' ') ? " linking on module " : " switching to module ") << targetMod << " (TG" << sourceTG << ")" << std::endl;
					mmdvm->SetSlotDynamic(slot, targetMod, slotTG);
					slotsChanged = true;
				}
				else
				{
					std::cout << m_Name << ": " << rpt1 << " TS" << (int)slot << " link attempt on a non-existing module" << std::endl;
					targetMod = ' ';
				}
			}

			if ( !closedTarget )
			{
				// a TG that maps to no module goes to the module the slot is busy
				// with, else its dynamic one, else its first static one; it answers
				// on that TG from now on
				if ( targetMod == ' ' && cmd != CMD_UNLINK && CallType == DMR_GROUP_CALL )
				{
					targetMod = SlotActiveModule(mmdvm, slot);
					if ( targetMod != ' ' && slotTG != 0 && slotTG != mmdvm->GetSlotTG(slot, targetMod) )
						mmdvm->SetSlotTG(slot, targetMod, slotTG);
				}
				Header->SetRpt2Module(targetMod);
				rpt2.SetCSModule(targetMod);
			}
			if ( slotsChanged )
				NotifyNodeUpdated(*client);

			// and now, re-check module is valid && that it's not a private call
			if ( !closedTarget && g_Reflector.IsValidModule(rpt2.GetCSModule()) && (CallType == DMR_GROUP_CALL) )
			{
				// yes, the stream opens with the first voice (OpenPendingCall())
				const uint16_t sid = Header->GetStreamId();
				SPendingCall &call = m_PendingCalls[sid];
				call.header = std::move(Header);
				call.ip = Ip;
				call.sourceTG = sourceTG;
				call.my = my;
				call.rpt1 = rpt1;
				call.rpt2 = rpt2;
				call.slot = slot;
				call.zeroFrames = 0;
				call.lastPacket.start();
			}
		}
		else
		{
			lastheard = true;
		}

		// release
		g_Reflector.ReleaseClients();

		// update last heard
		if ( lastheard )
		{
			g_Reflector.GetUsers()->Hearing(my, rpt1, rpt2, m_Name.c_str());
			g_Reflector.ReleaseUsers();
		}
	}
}

// the first voice of a waiting call: its stream opens now
void CRepeaterDmrProtocol::OpenPendingCall(uint16_t streamId)
{
	auto it = m_PendingCalls.find(streamId);
	if ( it == m_PendingCalls.end() )
		return;
	SPendingCall call = std::move(it->second);
	m_PendingCalls.erase(it);

	bool lastheard = false;
	std::shared_ptr<CClient>client = g_Reflector.GetClients()->FindClient(call.ip, GetProtocolType());
	if ( client )
	{
		auto stream = g_Reflector.OpenStream(call.header, client);
		if ( stream )
		{
			// the slot carries this call: nothing else goes out on it meanwhile
			auto *mmdvm = static_cast<CDmrmmdvmClient *>(client.get());
			mmdvm->SetSlotOwner(call.slot, call.rpt2.GetCSModule());
			// a call of the repeater on its dynamic module keeps it: the time
			// counts again from the end of the call (CheckDynamicTimeouts)
			if ( call.rpt2.GetCSModule() == mmdvm->GetSlotDynamic(call.slot) )
			{
				mmdvm->TouchSlotDynamic(call.slot);
				// the dashboard leaves the time out while it talks
				if ( !mmdvm->SwapSlotDynamicTalking(call.slot, true) && m_DynamicTimeout != 0 )
					NotifyNodeUpdated(*client);
			}
			// keep the handle
			m_Streams[stream->GetStreamId()] = stream;
			if (call.sourceTG != 0)
				stream->SetSourceTG(call.sourceTG);
			lastheard = true;
		}
	}
	g_Reflector.ReleaseClients();

	if ( lastheard )
	{
		g_Reflector.GetUsers()->Hearing(call.my, call.rpt1, call.rpt2, m_Name.c_str());
		g_Reflector.ReleaseUsers();
	}
}

// a waiting call that ends or times out without voice: no stream, no last heard
bool CRepeaterDmrProtocol::DropPendingCall(uint16_t streamId, const CIp &Ip, const char *why)
{
	auto it = m_PendingCalls.find(streamId);
	if ( it == m_PendingCalls.end() || !(it->second.ip == Ip) )
		return false;
	std::cout << m_Name << ": call from " << it->second.my << " to TG" << it->second.sourceTG << " " << why << " without voice (" << it->second.zeroFrames << " zero frames), ignored" << std::endl;
	m_PendingCalls.erase(it);
	return true;
}

void CRepeaterDmrProtocol::CheckPendingCalls(void)
{
	for ( auto it = m_PendingCalls.begin(); it != m_PendingCalls.end(); )
	{
		auto next = std::next(it);
		if ( it->second.lastPacket.time() > STREAM_TIMEOUT )
			DropPendingCall(it->first, it->second.ip, "timed out");
		it = next;
	}
}

////////////////////////////////////////////////////////////////////////////////////////
// private calls (DmrPrivate.h)

SSlotOwner *CRepeaterDmrProtocol::SlotOwner(CClient &client, uint8_t slot) const
{
	return static_cast<CRepeaterClient &>(client).SlotOwner(slot);
}

std::shared_ptr<CClient> CRepeaterDmrProtocol::ClientAt(const CIp &Ip) const
{
	const auto client = FindRepeater(&g_Reflector.GetLockedClients(), m_DmrdFrom);
	return ( client && client->GetIp() == Ip ) ? client : nullptr;
}

bool CRepeaterDmrProtocol::IsCommand(uint32_t dst) const
{
	return (dst >= 4000 && dst < 4027) || DmrDstIdToModule(dst) != ' ';
}

void CRepeaterDmrProtocol::SendPrivate(CBuffer &dmrd, CClient &client)
{
	SDmrd d;
	if ( !ParseDmrd(dmrd.data(), dmrd.size(), d) )
		return;
	const bool data = d.frameType == DMRMMDVM_FRAMETYPE_DATASYNC && d.dtypeVseq != DMR_DT_VOICE_LC_HEADER && d.dtypeVseq != DMR_DT_TERMINATOR_WITH_LC;
	if ( data && !IsDataDmrd(d) )
	{
		// rate 1: no packet of it is known for Hytera, on IPSC it needs the raw block (0x1F),
		// which this plugin does not carry
		CutPrivateMessage(d.streamId, "a data rate that the repeater does not take");
		return;
	}
	d.rptr = static_cast<CRepeaterClient &>(client).GetRptrId();
	if ( data && !d.unit )
		m_GroupTextsOut[d.streamId] = { d.rptr, d.dst };
	// without a talker alias every superframe has the voice LC: the vendor layers put it
	// where bursts B to E have none (bits 116 to 147)
	if ( !m_TalkerAlias && d.frameType == DMRMMDVM_FRAMETYPE_VOICE )
	{
		d.payload[14] &= 0xF0;
		d.payload[15] = d.payload[16] = d.payload[17] = 0;
		d.payload[18] &= 0x0F;
	}
	m_PrivateOut.push_back(d);
}

// a stream ID is in the DMRD as urfd has it in memory, SDmrd has it in network order
void CRepeaterDmrProtocol::CutPrivateMessage(uint32_t streamId, const char *why)
{
	// urfd does not follow a text to a talkgroup: its line is written here
	if ( const auto it = m_GroupTextsOut.find(streamId); it != m_GroupTextsOut.end() )
	{
		std::cout << m_Name << ": a text to TG" << it->second.second << " did not reach repeater " << it->second.first << ": " << why << std::endl;
		m_GroupTextsOut.erase(it);
		return;
	}
	CutPrivateCall(htonl(streamId), why);
}

// as DMRMMDVMProtocol.cpp: a text goes to the module a call to its talkgroup goes to, when the
// repeater is on it. It links none
char CRepeaterDmrProtocol::GroupTextModule(const CClient &client, uint8_t slot, uint32_t tg) const
{
	if ( tg == 4000 )
		return ' ';
	const auto &rpt = static_cast<const CDmrmmdvmClient &>(client);
	char mod = CallTGToModule(tg);
	if ( mod == ' ' )
		mod = SlotActiveModule(&rpt, slot);
	return (mod != ' ' && rpt.SlotOfModule(mod)) ? mod : ' ';
}

uint32_t CRepeaterDmrProtocol::GroupTextTG(const CClient &client, char module, uint8_t &slot) const
{
	const auto &rpt = static_cast<const CDmrmmdvmClient &>(client);
	slot = rpt.SlotOfModule(module);
	return slot ? GetClientTGForModule(&rpt, module, slot) : 0;
}

bool CRepeaterDmrProtocol::IsMessageWaiting(uint32_t wireId) const
{
	return IsDataWaiting(ntohl(wireId));
}

void CRepeaterDmrProtocol::FlushPrivate(void)
{
	std::vector<SDmrd> out;
	out.swap(m_PrivateOut);
	for ( const auto &d : out )
		SendDmrd(d);
}

////////////////////////////////////////////////////////////////////////////////////////
// queue helper

void CRepeaterDmrProtocol::HandleQueue(void)
{
	// deviation from DMRMMDVMProtocol.cpp: the frames go out as SDmrd through
	// SendDmrd, after the clients lock, instead of datagrams to the hotspots
	using SOutbox = std::vector<SDmrd>;
	const auto send = [this](const SOutbox &outbox)
	{
		for ( const auto &d : outbox )
			SendDmrd(d);
	};
	const auto toDmrd = [](const CBuffer &out, SDmrd &d) { return ParseDmrd(out.data(), out.size(), d); };

	while (! m_Queue.IsEmpty())
	{
		// get the packet
		auto packet = m_Queue.Pop();

		// get our sender's id
		const auto mod = packet->GetPacketModule();
		if ( IsPrivateCode(mod) )
		{
			HandlePrivatePacket(*packet);
			FlushPrivate();
			continue;
		}

		// determine outbound slot from TGMap
		uint8_t outSlot = m_TGMap.ModuleToTimeslot(mod);
		if (outSlot == 0) outSlot = DMR_SLOT2;  // default TS2
		SCacheKey cacheKey{mod, outSlot};

		// header and terminator are built per-client (LC payload contains DstId)
		// voice frames are built once and patched per-client (only DMRD header bytes)
		bool isHeader = packet->IsDvHeader();
		bool isTerminator = !isHeader && packet->IsLastPacket();

		if ( isHeader )
		{
			// a talker without a DMR ID (registered in no ID database) does not go out,
			// unless FallbackDmrId is set, as on the DMR networks (MMDVMClient) and NXDN
			auto &cache = m_StreamsCache[cacheKey];
			const auto &hdr = (const CDvHeaderPacket &)*packet.get();
			cache.m_bDropped = (0 == hdr.GetMyCallsign().GetDmrid()) && (0 == m_DefaultId);
			if ( cache.m_bDropped )
			{
				static std::set<char> warned;
				if (warned.insert(mod).second)
					std::cout << m_Name << ": dropping outbound stream from " << hdr.GetMyCallsign() << " on module " << mod << " - no DMR ID" << std::endl;
				continue;
			}
			// update local stream cache
			StartCache(cache, hdr);
			// deviation from DMRMMDVMProtocol.cpp: no alias with <prefix>TalkerAlias = false
			if ( !m_TalkerAlias )
				cache.m_TalkerAlias.clear();
		}
		// a stream without a DMR ID: its frames and its end as well
		else if ( m_StreamsCache[cacheKey].m_bDropped )
		{
			continue;
		}
		else
		{
			// voice frame — update local stream cache or encode triplet; also
			// the last one, DMR+ sends voice with it (a DMR terminator has
			// none, sub id 0): its burst goes out before the terminator
			auto &cache = m_StreamsCache[cacheKey];
			// deviation from DMRMMDVMProtocol.cpp: no alias at all, the source's
			// neither (never collected whole), with <prefix>TalkerAlias = false
			if ( !m_TalkerAlias )
				cache.m_SourceTA = CDmrTalkerAliasIn();
			CBuffer out;
			SDmrd voice;
			if ( EncodeBurst(cache, *packet, &out, m_DefaultId) && toDmrd(out, voice) )
			{
				// send voice to all linked clients, patching DstId and rptrId per-client;
				// gathered under the clients lock and sent after it
				SOutbox outbox;
				CClients *clients = g_Reflector.GetClients();
				for ( const auto &client : clients->OfProtocol(GetProtocolType()) )
				{
					auto rpt = std::static_pointer_cast<CRepeaterClient>(client);
					if ( const uint8_t clientSlot = TakeSlotFor(rpt.get(), mod) )
					{
						SDmrd d = voice;
						d.slot = clientSlot;
						d.dst = GetClientTGForModule(rpt.get(), mod, clientSlot);
						d.rptr = rpt->GetRptrId();
						outbox.push_back(d);
					}
				}
				g_Reflector.ReleaseClients();
				send(outbox);
			}
		}

		// header and terminator: build per-client with correct DstId in LC payload
		if ( isHeader || isTerminator )
		{
			SOutbox outbox;
			CClients *clients = g_Reflector.GetClients();
			for ( const auto &client : clients->OfProtocol(GetProtocolType()) )
			{
				auto rpt = std::static_pointer_cast<CRepeaterClient>(client);
				if ( const uint8_t clientSlot = TakeSlotFor(rpt.get(), mod) )
				{
					uint32_t clientTG = GetClientTGForModule(rpt.get(), mod, clientSlot);

					// the header's DstId for this client
					CDvHeaderPacket &hdr = isHeader
						? (CDvHeaderPacket &)*packet.get()
						: m_StreamsCache[cacheKey].m_dvHeader;

					// the actual TG goes to the encoder (the LC carries it)
					CBuffer out;
					if ( isHeader )
					{
						EncodeMMDVMHeaderPacket(hdr, m_StreamsCache[cacheKey].m_uiSeqId, &out, clientTG, m_DefaultId);
					}
					else
					{
						EncodeLastMMDVMPacket(hdr, m_StreamsCache[cacheKey].m_uiSeqId, &out, clientTG, m_DefaultId);
					}

					// patch timeslot and rptrId
					SDmrd d;
					if ( !toDmrd(out, d) )
						continue;
					d.slot = clientSlot;
					d.rptr = rpt->GetRptrId();
					outbox.push_back(d);
				}
			}
			g_Reflector.ReleaseClients();
			send(outbox);

			if ( isHeader )
				m_StreamsCache[cacheKey].m_uiSeqId = 1;
			else
				m_StreamsCache[cacheKey].m_uiSeqId = (m_StreamsCache[cacheKey].m_uiSeqId + 1) & 0xFF;
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////
// dynamic modules

void CRepeaterDmrProtocol::CheckDynamicTimeouts(void)
{
	m_DynamicWaiting = false;
	const unsigned timeout = m_DynamicTimeout;
	if ( timeout == 0 )
		return;
	CClients *clients = g_Reflector.GetClients();
	auto it = clients->begin();
	std::shared_ptr<CClient>client = nullptr;
	while ( (client = clients->FindNextClient(GetProtocolType(), it)) != nullptr )
	{
		auto *mmdvm = static_cast<CRepeaterClient *>(client.get());
		bool changed = false;
		for ( uint8_t slot = DMR_SLOT1; slot <= DMR_SLOT2; slot++ )
		{
			const char dyn = mmdvm->GetSlotDynamic(slot);
			if ( dyn == ' ' )
				continue;
			// the repeater talks on it: the time starts when its call ends
			if ( client->GetModuleMastered() == dyn )
			{
				mmdvm->TouchSlotDynamic(slot);
				mmdvm->SwapSlotDynamicTalking(slot, true);
				continue;
			}
			if ( mmdvm->SwapSlotDynamicTalking(slot, false) )
				changed = true;	// its call ended: the new expiry to the dashboard
			if ( !mmdvm->IsSlotDynamicExpired(slot) )
				continue;
			// a call from the module going out on the slot right now ends first
			// (its stream closes, a gap in it does not end it); calls coming in
			// do not keep the module, a pause between them drops it
			if ( mmdvm->GetSlotOwner(slot) == dyn )
			{
				auto stream = g_Reflector.GetStream(dyn);
				if ( stream && stream->IsOpen() )
				{
					m_DynamicWaiting = true;
					continue;
				}
			}
			// the repeater keyed up on it and its call waits for the first voice
			if ( HasPendingCall(client->GetIp(), slot, dyn) )
				continue;
			std::cout << m_Name << ": " << client->GetCallsign() << " TS" << (int)slot << " dynamic module " << dyn << " expired after " << (timeout / 60) << " min" << std::endl;
			mmdvm->ClearSlotDynamic(slot);
			changed = true;
		}
		if ( changed )
			NotifyNodeUpdated(*client);
	}
	g_Reflector.ReleaseClients();
}

void CRepeaterDmrProtocol::LoadDynamicTimeout(bool notify)
{
	// a slot's dynamic module goes after this many minutes without a call of the
	// repeater on it, as on BrandMeister; 0 keeps it until TG 4000 or another one
	const std::string key = m_Prefix + "DynamicTimeout";
	const unsigned timeout = 60 * (g_Configure.Contains(key) ? g_Configure.GetUnsigned(key) : DMRMMDVM_DYNAMIC_TIMEOUT);
	const unsigned old = m_DynamicTimeout.exchange(timeout);
	if ( !notify )
		return;
	// the repeaters take the new time (urfd's expiry and dashboards read it from
	// them); with another time the dashboards get the new expiry of every repeater
	CClients *clients = g_Reflector.GetClients();
	auto it = clients->begin();
	std::shared_ptr<CClient>client = nullptr;
	while ( (client = clients->FindNextClient(GetProtocolType(), it)) != nullptr )
	{
		auto *mmdvm = static_cast<CRepeaterClient *>(client.get());
		mmdvm->SetDynamicTimeout(timeout);
		if ( old != timeout && (mmdvm->GetSlotDynamic(1) != ' ' || mmdvm->GetSlotDynamic(2) != ' ') )
			NotifyNodeUpdated(*client);
	}
	g_Reflector.ReleaseClients();
}

bool CRepeaterDmrProtocol::HasPendingCall(const CIp &ip, uint8_t slot, char module) const
{
	for ( const auto &p : m_PendingCalls )
		if ( p.second.ip == ip && p.second.slot == slot && p.second.rpt2.GetCSModule() == module )
			return true;
	return false;
}

void CRepeaterDmrProtocol::NotifyNodeUpdated(const CClient &client)
{
	CNotifierManager::Instance().Dispatch("client_updated", [&]() -> nlohmann::json { return NodeJson(client); });
}

////////////////////////////////////////////////////////////////////////////////////////
// frame decoding helpers

bool CRepeaterDmrProtocol::IsValidDvHeaderPacket(const SDmrd &d, std::unique_ptr<CDvHeaderPacket> &header, uint8_t *cmd, uint8_t *CallType, uint8_t *slot)
{
	*cmd = CMD_NONE;

	// frame details
	uint8_t uiFrameType = d.frameType;
	uint8_t uiSlot = (d.slot == 2) ? DMR_SLOT2 : DMR_SLOT1;
	uint8_t uiCallType = d.unit ? DMR_PRIVATE_CALL : DMR_GROUP_CALL;
	uint8_t uiSlotType = d.dtypeVseq;
	if ( (uiFrameType == DMRMMDVM_FRAMETYPE_DATASYNC) &&
			(uiSlotType == MMDVM_SLOTTYPE_HEADER) )
	{
		// extract sync
		uint8_t dmrsync[7];
		dmrsync[0] = d.payload[13] & 0x0F;
		memcpy(&dmrsync[1], &d.payload[14], 5);
		dmrsync[6] = d.payload[19] & 0xF0;
		// and check
		if ( (memcmp(dmrsync, g_DmrSyncMSData, sizeof(dmrsync)) == 0) ||
				(memcmp(dmrsync, g_DmrSyncBSData, sizeof(dmrsync)) == 0))
		{
			// crack DMR header
			uint32_t uiSrcId = d.src;
			uint32_t uiDstId = d.dst;
			uint32_t uiRptrId = d.rptr;
			uint16_t uiStreamId = DmrdStreamId(d, uiSlot);

			// call type and slot
			*CallType = uiCallType;
			*slot = uiSlot;

			// the module of the TG (a group call: also the primary TG of a
			// MMDVMClient link, e.g. a TG booked dynamically on BrandMeister)
			const char dstModule = (uiCallType == DMR_GROUP_CALL) ? CallTGToModule(uiDstId) : DmrDstIdToModule(uiDstId);

			// link/unlink command ?
			if ( uiDstId == 4000 )
			{
				*cmd = CMD_UNLINK;
			}
			else if ( dstModule != ' ' )
			{
				*cmd = CMD_LINK;
			}
			else
			{
				*cmd = CMD_NONE;
			}

			// build DVHeader
			// resolve extended DMR IDs to base for callsign lookup
			uint32_t mySrcId = (uiSrcId > 9999999) ? uiSrcId / 100 : uiSrcId;
			// deviation from DMRMMDVMProtocol.cpp: RPT1 is the repeater's client callsign, its own one
			// when the repeater ID is in no DMR ID database (most are not); the database lookup alone
			// leaves RPT1 empty, the header invalid, and the call open only late with its first voice
			CCallsign rpt1 = RepeaterCallsign(uiRptrId);

			CCallsign rpt2 = m_ReflectorCallsign;
			rpt2.SetCSModule(dstModule);

			// and packet
			header = std::unique_ptr<CDvHeaderPacket>(new CDvHeaderPacket(mySrcId, CCallsign("CQCQCQ"), rpt1, rpt2, uiStreamId, 0, 0));
			if ( header && header->IsValid() )
				return true;
		}
	}
	return false;
}

bool CRepeaterDmrProtocol::IsValidDvFramePacket(const CIp &Ip, const SDmrd &d, std::unique_ptr<CDvHeaderPacket> &header, std::array<std::unique_ptr<CDvFramePacket>, 3> &frames)
{
	// frame details
	uint8_t uiFrameType = d.frameType;
	uint8_t uiSlot = (d.slot == 2) ? DMR_SLOT2 : DMR_SLOT1;
	uint8_t uiCallType = d.unit ? DMR_PRIVATE_CALL : DMR_GROUP_CALL;
	if ( ((uiFrameType == DMRMMDVM_FRAMETYPE_VOICE) || (uiFrameType == DMRMMDVM_FRAMETYPE_VOICESYNC)) &&
			(uiCallType == DMR_GROUP_CALL) )
	{
		// crack DMR header
		uint32_t uiSrcId = d.src;
		uint32_t uiDstId = d.dst;
		uint32_t uiRptrId = d.rptr;
		uint8_t uiVoiceSeq = d.dtypeVseq;
		uint16_t uiStreamId = DmrdStreamId(d, uiSlot);

		auto stream = GetStream(uiStreamId, &Ip);
		auto pending = m_PendingCalls.find(uiStreamId);
		if ( pending != m_PendingCalls.end() && !(pending->second.ip == Ip) )
			pending = m_PendingCalls.end();
		if ( !stream && pending == m_PendingCalls.end() )
		{
			// rate-limit: only log once per stream ID
			static uint16_t lastLateEntryId = 0;
			if (uiStreamId != lastLateEntryId)
			{
				lastLateEntryId = uiStreamId;
				std::cout << m_Name << ": late entry voice frame, stream " << CUtils::Hex(uiStreamId, false) << " on TS" << (int)uiSlot << " from " << Ip << std::endl;
			}
			uint8_t cmd;

			// the module of the TG, as for a header (a group call: only those come here)
			const char dstModule = CallTGToModule(uiDstId);

			// link/unlink command ?
			if ( uiDstId == 4000 )
			{
				cmd = CMD_UNLINK;
			}
			else if ( dstModule != ' ' )
			{
				cmd = CMD_LINK;
			}
			else
			{
				cmd = CMD_NONE;
			}

			// build DVHeader — resolve extended DMR IDs to base
			uint32_t mySrcId = (uiSrcId > 9999999) ? uiSrcId / 100 : uiSrcId;
			// deviation from DMRMMDVMProtocol.cpp: RPT1 as in IsValidDvHeaderPacket
			CCallsign rpt1 = RepeaterCallsign(uiRptrId);

			CCallsign rpt2 = m_ReflectorCallsign;
			rpt2.SetCSModule(dstModule);

			// and packet
			header = std::unique_ptr<CDvHeaderPacket>(new CDvHeaderPacket(mySrcId, CCallsign("CQCQCQ"), rpt1, rpt2, uiStreamId, 0, 0));

			if ( g_GateKeeper.MayTransmit(header->GetMyCallsign(), Ip, GetProtocolType()) )
			{
				// handle it
				OnDvHeaderPacketIn(header, Ip, cmd, uiCallType, uiSlot, uiDstId);
			}
		}

		// crack payload
		uint8_t dmrframe[33];
		uint8_t dmr3ambe[27];
		uint8_t dmrambe[9];
		uint8_t dmrsync[7];
		// get the 33 bytes ambe
		memcpy(dmrframe, d.payload.data(), 33);
		// extract the 3 ambe frames
		memcpy(dmr3ambe, dmrframe, 14);
		dmr3ambe[13] &= 0xF0;
		dmr3ambe[13] |= (dmrframe[19] & 0x0F);
		memcpy(&dmr3ambe[14], &dmrframe[20], 13);
		// extract sync
		dmrsync[0] = dmrframe[13] & 0x0F;
		memcpy(&dmrsync[1], &dmrframe[14], 5);
		dmrsync[6] = dmrframe[19] & 0xF0;

		// and create 3 dv frames
		// frame1
		memcpy(dmrambe, &dmr3ambe[0], 9);
		frames[0] = std::unique_ptr<CDvFramePacket>(new CDvFramePacket(dmrambe, dmrsync, uiStreamId, uiVoiceSeq, 1, false));

		// frame2
		memcpy(dmrambe, &dmr3ambe[9], 9);
		frames[1] = std::unique_ptr<CDvFramePacket>(new CDvFramePacket(dmrambe, dmrsync, uiStreamId, uiVoiceSeq, 2, false));

		// frame3
		memcpy(dmrambe, &dmr3ambe[18], 9);
		frames[2] = std::unique_ptr<CDvFramePacket>(new CDvFramePacket(dmrambe, dmrsync, uiStreamId, uiVoiceSeq, 3, false));

		// a call that waits for its first voice: three frames of zero bytes
		// are none, anything else opens its stream (the late entry above
		// may have just made it wait)
		pending = m_PendingCalls.find(uiStreamId);
		if ( !stream && pending != m_PendingCalls.end() && pending->second.ip == Ip )
		{
			bool zero = true;
			for ( auto b : dmr3ambe )
				zero = zero && (b == 0);
			if ( zero )
			{
				pending->second.zeroFrames += 3;
				pending->second.lastPacket.start();
				for ( auto &f : frames )
					f.reset();
				return true;
			}
			OpenPendingCall(uiStreamId);
		}

		// check
		if (frames[0] && frames[1] && frames[2])
			return true;
	}
	return false;
}

bool CRepeaterDmrProtocol::IsValidDvLastFramePacket(const SDmrd &d, std::unique_ptr<CDvFramePacket> &frame)
{
	// frame details
	uint8_t uiFrameType = d.frameType;
	uint8_t uiSlot = (d.slot == 2) ? DMR_SLOT2 : DMR_SLOT1;
	uint8_t uiCallType = d.unit ? DMR_PRIVATE_CALL : DMR_GROUP_CALL;
	uint8_t uiSlotType = d.dtypeVseq;
	// private calls (module link commands) never open a stream, so their terminator has none to close
	if ( (uiFrameType == DMRMMDVM_FRAMETYPE_DATASYNC) &&
			(uiSlotType == MMDVM_SLOTTYPE_TERMINATOR) &&
			(uiCallType == DMR_GROUP_CALL) )
	{
		// extract sync
		uint8_t dmrsync[7];
		dmrsync[0] = d.payload[13] & 0x0F;
		memcpy(&dmrsync[1], &d.payload[14], 5);
		dmrsync[6] = d.payload[19] & 0xF0;
		// and check
		if ( (memcmp(dmrsync, g_DmrSyncMSData, sizeof(dmrsync)) == 0) ||
				(memcmp(dmrsync, g_DmrSyncBSData, sizeof(dmrsync)) == 0))
		{
			uint16_t uiStreamId = DmrdStreamId(d, uiSlot);

			// the last frame: AMBE+2 silence (72 zero bits would decode as voice)
			uint8_t ambe[9];
			memcpy(ambe, AMBE72_SILENCE, sizeof(ambe));

			// and packet
			frame = std::unique_ptr<CDvFramePacket>(new CDvFramePacket(ambe, dmrsync, uiStreamId, 0, 0, true));
			if (frame)
				return true;
		}
	}
	return false;
}

// The DMRD stream id has 32 bits, urfd's have 16: fold it, with the slot, so
// the calls on the two slots of a repeater get streams of their own. The bytes
// as they are in the frame (SDmrd keeps them big endian)
uint16_t CRepeaterDmrProtocol::DmrdStreamId(const SDmrd &d, uint8_t slot)
{
	const uint8_t sid[4] = { (uint8_t)(d.streamId >> 24), (uint8_t)(d.streamId >> 16), (uint8_t)(d.streamId >> 8), (uint8_t)d.streamId };
	uint16_t id = (uint16_t)(((sid[0] ^ sid[2]) << 8) | (sid[1] ^ sid[3]));
	if ( slot == DMR_SLOT2 )
		id ^= 0x8000;
	// OpenStream refuses a stream id of 0
	return (id != 0) ? id : 1;
}

////////////////////////////////////////////////////////////////////////////////////////
// DestId to Module helper

char CRepeaterDmrProtocol::DmrDstIdToModule(uint32_t tg) const
{
	// first check TG map (static + dynamic)
	char mod = m_TGMap.TGToModule(tg);
	if (mod != ' ')
		return mod;
	// fallback: legacy 4001-4026 module linking
	if (tg > 4000 && tg < 4027)
	{
		const char m = 'A' + (tg - 4001U);
		if (g_Reflector.IsValidModule(m))
			return m;
	}
	return ' ';
}

char CRepeaterDmrProtocol::CallTGToModule(uint32_t tg) const
{
	const char mod = DmrDstIdToModule(tg);
	if (mod != ' ')
		return mod;
	// a TG the server does not map: a TG booked for a link (UpdateLinkTGs)
	const auto it = m_LinkTGs.find(tg);
	return (it == m_LinkTGs.end()) ? ' ' : it->second;
}

void CRepeaterDmrProtocol::UpdateLinkTGs(void)
{
	// the TGs booked on the admin page for an MMDVMClient link (e.g. on
	// BrandMeister), as their primary TG on a module open to the plugin: a
	// repeater keying up on one links that module. Not a secondary TG (RX only, a
	// call there would go out to the network on another TG), not the links' TGs
	// from urfd.ini (TG9 of a link would pull an XLX style repeater off its module).
	// Also while the link logs in again (after each booking). Built here, in the
	// protocol's thread, so a call takes no lock; when another thread holds the
	// protocols lock (start, admin) the previous list stays until the next try.
	// A TG two links booked on different modules is left out.
	std::unordered_map<uint32_t, char> tgs;
	std::set<uint32_t> ambiguous;
	auto &protocols = g_Reflector.GetProtocols();
	if (!protocols.TryLock())
		return;
	for (auto *cli : protocols.MmdvmClients())
	{
		for (const auto &m : cli->GetTGMap().GetAllMappings())
		{
			if (m.is_static || !m.is_primary || m.tg == 4000 || !g_Reflector.IsValidModule(m.module) || !g_Reflector.IsModuleOpenTo(m.module, GetProtocolType()))
				continue;
			auto ins = tgs.emplace(m.tg, m.module);
			if (!ins.second && ins.first->second != m.module)
				ambiguous.insert(m.tg);
		}
	}
	protocols.Unlock();
	for (uint32_t tg : ambiguous)
	{
		tgs.erase(tg);
		if (m_LinkTGsAmbiguous.find(tg) == m_LinkTGsAmbiguous.end())
			std::cout << m_Name << ": TG" << tg << " is booked on different modules by two MMDVMClient links, repeaters keying up on it are not linked by it" << std::endl;
	}
	m_LinkTGsAmbiguous.swap(ambiguous);
	m_LinkTGs.swap(tgs);
}

uint32_t CRepeaterDmrProtocol::ModuleToDmrDestId(char m) const
{
	uint32_t tg = m_TGMap.ModuleToTG(m);
	if (tg != 0)
		return tg;
	// fallback: legacy
	return (uint32_t)(m - 'A') + 4001;
}

uint32_t CRepeaterDmrProtocol::GetClientTGForModule(const CDmrmmdvmClient *client, char mod, uint8_t slot) const
{
	const uint32_t tg = client->GetSlotTG(slot, mod);
	return (tg != 0) ? tg : ModuleToDmrDestId(mod);  // fallback to primary TG
}

uint8_t CRepeaterDmrProtocol::TakeSlotFor(CDmrmmdvmClient *client, char mod) const
{
	if ( client->GetModuleMastered() == mod )
		return 0;
	const uint8_t slot = client->SlotOfModule(mod);
	if ( slot == 0 )
		return 0;
	// one call per slot: another module's call holds it until it has been
	// quiet for the hang time, then the next packet takes it
	const char owner = client->GetSlotOwner(slot);
	if ( owner != mod && owner != ' ' && client->GetSlotOwnerTime(slot).time() < MMDVM_SLOT_HANGTIME )
		return 0;
	client->SetSlotOwner(slot, mod);
	return slot;
}

char CRepeaterDmrProtocol::SlotActiveModule(const CDmrmmdvmClient *client, uint8_t slot) const
{
	const char owner = client->GetSlotOwner(slot);
	const auto &mods = client->GetSlotModules(slot);
	if ( owner != ' ' && client->GetSlotOwnerTime(slot).time() < MMDVM_SLOT_HANGTIME && mods.find(owner) != std::string::npos )
		return owner;
	if ( client->GetSlotDynamic(slot) != ' ' )
		return client->GetSlotDynamic(slot);
	return mods.empty() ? ' ' : mods[0];
}

void CRepeaterDmrProtocol::ApplyOptions(CDmrmmdvmClient *client, const std::string &options)
{
	// TS1=26363;TS2=262,2625 (also BrandMeister's TS1_1=..;TS1_2=..); other keys
	// (FreeDMR's DIAL, VOICE, ...) are not ours
	const auto isSpace = [](unsigned char c) { return std::isspace(c) != 0; };
	const auto isDigit = [](unsigned char c) { return std::isdigit(c) != 0; };
	std::vector<std::pair<char, uint32_t>> statics[2];
	std::string text = options.substr(0, options.find('\0'));
	std::stringstream items(text);
	std::string item;
	while ( std::getline(items, item, ';') )
	{
		const auto eq = item.find('=');
		if ( eq == std::string::npos )
			continue;
		std::string key = item.substr(0, eq);
		key.erase(std::remove_if(key.begin(), key.end(), isSpace), key.end());
		std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return (char)std::toupper(c); });
		uint8_t slot = 0;
		if ( key == "TS1" || key.rfind("TS1_", 0) == 0 )
			slot = 1;
		else if ( key == "TS2" || key.rfind("TS2_", 0) == 0 )
			slot = 2;
		else
			continue;
		std::stringstream tgs(item.substr(eq + 1));
		std::string word;
		while ( std::getline(tgs, word, ',') )
		{
			word.erase(std::remove_if(word.begin(), word.end(), isSpace), word.end());
			if ( word.empty() || word.size() > 8 || !std::all_of(word.begin(), word.end(), isDigit) )
			{
				if ( !word.empty() )
					std::cout << m_Name << ": " << client->GetCallsign() << " option TS" << (int)slot << "=" << word << " is no TG, ignored" << std::endl;
				continue;
			}
			const uint32_t tg = (uint32_t)std::stoul(word);
			if ( tg == 0 )
				continue;
			const char m = DmrDstIdToModule(tg);
			if ( m == ' ' )
			{
				std::cout << m_Name << ": " << client->GetCallsign() << " option TS" << (int)slot << " TG" << tg << " maps to no module, ignored" << std::endl;
				continue;
			}
			if ( !g_Reflector.IsValidModule(m) )
			{
				std::cout << m_Name << ": " << client->GetCallsign() << " option TS" << (int)slot << " TG" << tg << ": module " << m << " does not exist, ignored" << std::endl;
				continue;
			}
			if ( !g_Reflector.MayLinkModule(m, GetProtocolType()) )
				continue;	// logs the refusal
			bool taken = false;
			for ( const auto &list : statics )
				for ( const auto &e : list )
					taken = taken || (e.first == m);
			if ( taken )
			{
				std::cout << m_Name << ": " << client->GetCallsign() << " option TS" << (int)slot << " TG" << tg << ": module " << m << " is static already, ignored" << std::endl;
				continue;
			}
			statics[slot - 1].emplace_back(m, tg);
		}
	}

	bool changed = false;
	for ( uint8_t s = 1; s <= 2; s++ )
	{
		// unchanged: the same modules on the same TGs (a TG changed by a key-up
		// on an unmapped TG comes back)
		std::string mods;
		bool sameTGs = true;
		for ( const auto &e : statics[s - 1] )
		{
			mods += e.first;
			sameTGs = sameTGs && (client->GetSlotTG(s, e.first) == e.second);
		}
		if ( mods == client->GetSlotStatics(s) && sameTGs )
			continue;
		client->SetSlotStatics(s, statics[s - 1]);
		changed = true;
		std::cout << m_Name << ": " << client->GetCallsign() << " TS" << (int)s << " static";
		if ( statics[s - 1].empty() )
			std::cout << ": none";
		for ( const auto &e : statics[s - 1] )
			std::cout << " " << e.first << " (TG" << e.second << ")";
		std::cout << std::endl;
	}
	if ( changed )
		NotifyNodeUpdated(*client);
}

uint32_t CRepeaterDmrProtocol::SlotTGForLink(uint32_t tg, uint8_t callType) const
{
	// a module linked with a legacy XLX private call 4001-4026 is served on TG9,
	// as xlxd does; DMRGateway's XLX network takes nothing else. A group call
	// to 4001-4026 keeps its TG.
	if (callType == DMR_PRIVATE_CALL && tg > 4000 && tg < 4027 && m_TGMap.TGToModule(tg) == ' ')
		return 9;
	return tg;
}

RPT_NS_END
