// A repeater of the plugin, as an urfd client
//
// Its slots (static modules from its options, a dynamic module per slot, one call
// per slot) are the ones of urfd's MMDVM hotspot client, inherited unchanged.
//
// Built on urfd's DMRMMDVMClient.h:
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

#include <atomic>
#include <cstdint>
#include <string>
#include <nlohmann/json.hpp>

#include "DMRMMDVMClient.h"

#include "core/Ns.h"

RPT_NS_BEGIN

class CRepeaterClient : public CDmrmmdvmClient
{
public:
	CRepeaterClient(const CCallsign &, const CIp &, EProtocol, const char *protocolName, uint32_t rptrId);
	virtual ~CRepeaterClient() {}

	// identity: the plugin's protocol
	EProtocol GetProtocol(void) const override       { return m_Protocol; }
	const char *GetProtocolName(void) const override { return m_ProtocolName.c_str(); }

	// the vendor layer removes dead repeaters itself (RemoveRepeater)
	bool IsAlive(void) const override                { return true; }

	uint32_t GetRptrId(void) const                   { return m_RptrId; }

	// the plugin's own DynamicTimeout (seconds, 0: never) instead of [MMDVM]'s; urfd
	// reads it from its dashboard and admin threads, the protocol sets it
	unsigned DynamicTimeout(void) const override     { return m_DynamicTimeout; }
	void SetDynamicTimeout(unsigned seconds)         { m_DynamicTimeout = seconds; }

	// vendor fields for the admin status (mode, firmware, ...)
	nlohmann::json Info;

private:
	EProtocol m_Protocol = EProtocol::none;
	std::string m_ProtocolName;
	uint32_t m_RptrId = 0;
	std::atomic<unsigned> m_DynamicTimeout { 60 * DMRMMDVM_DYNAMIC_TIMEOUT };
};

RPT_NS_END
