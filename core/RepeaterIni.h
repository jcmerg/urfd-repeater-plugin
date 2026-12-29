// The keys [IPSC] and [Hytera] share in urfd.ini, stored as <prefix><Key> in g_Configure
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "Configure.h"

#include "core/Ns.h"

RPT_NS_BEGIN

// A plugin's Configure: SetDefaults, then Key for every line of its section that is
// none of its own, then Finish, and Check when the protocol is enabled
class CRepeaterIni
{
public:
	// prefix: of the keys in g_Configure ("ipsc"), name: the section, for the log ("IPSC")
	CRepeaterIni(const std::string &prefix, const std::string &name);

	// KeepaliveTimeout 60, TalkerAlias true, DynamicTimeout as [MMDVM], Debug false
	void SetDefaults(CConfigure &cfg);
	// AllowedIds, AllowedIps, KeepaliveTimeout, TalkerAlias, DynamicTimeout, FallbackDmrId,
	// BlockProtocols, Debug, TGs, TG<n>, Repeater<id>, Callsign<id>; true: the key was one of them
	// (error set on a bad value, which is logged)
	bool Key(CConfigure &cfg, const std::string &key, const std::string &value, bool &error);
	// TGs = auto, then writes TG<n>, Repeater<id> and Callsign<id>; true on an error
	bool Finish(CConfigure &cfg);
	// when <prefix>Enable is set: the allow lists, the bad TG lines and the repeaters'
	// static TGs, which must be in the TG map; true on an error
	bool Check(const CConfigure &cfg) const;

private:
	std::string m_Prefix, m_Name, m_Err;
	std::string m_AutoTGs;	// TGs = auto[,TS1|TS2]
	std::map<uint32_t, std::string> m_TGs;	// TG<n> = <Module>[,TS<1|2>]
	std::map<uint32_t, std::string> m_Repeaters;	// Repeater<id> = TS1=..;TS2=..
	std::map<uint32_t, std::string> m_Callsigns;	// Callsign<id>
	std::vector<std::string> m_BadTGs;	// checked when the protocol is on
};

RPT_NS_END
