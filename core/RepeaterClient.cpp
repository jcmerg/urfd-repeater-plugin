// A repeater of the plugin, as an urfd client
//
// Built on urfd's DMRMMDVMClient.cpp:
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

#include "core/RepeaterClient.h"

RPT_NS_BEGIN

CRepeaterClient::CRepeaterClient(const CCallsign &callsign, const CIp &ip, EProtocol protocol, const char *protocolName, uint32_t rptrId)
	: CDmrmmdvmClient(callsign, ip)
	, m_Protocol(protocol)
	, m_ProtocolName(protocolName ? protocolName : "")
	, m_RptrId(rptrId)
{
	SetRawDmrId(rptrId);
}

CRepeaterClient::CRepeaterClient(const CRepeaterClient &client)
	: CDmrmmdvmClient(client)
	, Info(client.Info)
	, m_Protocol(client.m_Protocol)
	, m_ProtocolName(client.m_ProtocolName)
	, m_RptrId(client.m_RptrId)
{
}

// deviation from DMRMMDVMClient.cpp: IsSlotDynamicExpired takes [MMDVM]'s
// DynamicTimeout (a static of the class); the plugin has its own
bool CRepeaterClient::IsSlotDynamicExpiredAfter(uint8_t slot, unsigned timeout) const
{
	return ValidSlot(slot) && m_Slot[slot-1].dynamic != ' ' && timeout != 0 && m_Slot[slot-1].dynamicTime.time() >= timeout;
}

RPT_NS_END
