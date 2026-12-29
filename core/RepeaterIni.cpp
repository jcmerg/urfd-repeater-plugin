// The keys [IPSC] and [Hytera] share in urfd.ini, stored as <prefix><Key> in g_Configure
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#include "core/RepeaterIni.h"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <set>

#include "Defines.h"
#include "Global.h"

#include "core/RepeaterCallsign.h"
#include "core/RepeaterConfig.h"

RPT_NS_BEGIN

namespace
{
// "<Module>[,TS1|TS2]" of a TG line, as [MMDVM]
bool IsTGValue(const CConfigure &cfg, const std::string &value)
{
	if (value.empty() || !std::isupper((unsigned char)value[0]) || std::string::npos == cfg.GetString(g_Keys.modules.modules).find(value[0]))
		return false;
	if (value.size() == 1)
		return true;
	const std::string ts = Upper(value.substr(1));
	return ts == ",TS1" || ts == ",TS2";
}
}	// namespace

CRepeaterIni::CRepeaterIni(const std::string &prefix, const std::string &name)
	: m_Prefix(prefix), m_Name(name), m_Err("ERROR: [" + name + "] ")
{
}

void CRepeaterIni::SetDefaults(CConfigure &cfg)
{
	cfg.Set(m_Prefix + "KeepaliveTimeout", 60u);
	cfg.Set(m_Prefix + "TalkerAlias", true);
	cfg.Set(m_Prefix + "DynamicTimeout", unsigned(DMRMMDVM_DYNAMIC_TIMEOUT));
	cfg.Set(m_Prefix + "Debug", false);
}

bool CRepeaterIni::Key(CConfigure &cfg, const std::string &key, const std::string &value, bool &error)
{
	if (key == "AllowedIds" || key == "AllowedIps" || key == "BlockProtocols")
		cfg.Set(m_Prefix + key, value);
	else if (key == "KeepaliveTimeout")
		cfg.Set(m_Prefix + key, CConfigure::ParseUnsigned(value, m_Name + " KeepaliveTimeout", 10, 600, 60));
	else if (key == "TalkerAlias" || key == "Debug")
		cfg.Set(m_Prefix + key, IS_TRUE(value[0]));
	else if (key == "DynamicTimeout")	// minutes, 0 = never, as [MMDVM]
		cfg.Set(m_Prefix + key, CConfigure::ParseUnsigned(value, m_Name + " DynamicTimeout", 0, 1440, DMRMMDVM_DYNAMIC_TIMEOUT));
	else if (key == "FallbackDmrId")
		cfg.Set(m_Prefix + key, CConfigure::ParseUnsigned(value, m_Name + " FallbackDmrId", 0, 999999999, 0));
	else if (key == "TGs")
		m_AutoTGs = value;
	else if (key.compare(0, 2, "TG") == 0)
	{
		const std::string n = key.substr(2);
		if (!AllDigits(n, 8) || std::stoul(n) == 0)
		{
			std::cerr << m_Err << key << ": a TG has 1 to 8 digits" << std::endl;
			error = true;
		}
		else if (!IsTGValue(cfg, value))
			m_BadTGs.push_back(key + " = " + value);
		else
			m_TGs[uint32_t(std::stoul(n))] = std::string(1, value[0]) + (value.size() > 1 ? Upper(value.substr(1)) : std::string());
	}
	else if (key.compare(0, 8, "Repeater") == 0)
	{
		std::set<uint32_t> id;
		std::string bad;
		if (!ParseIdList(key.substr(8), id, bad) || id.size() != 1)
		{
			std::cerr << m_Err << key << ": a repeater is Repeater<id> with its DMR ID" << std::endl;
			error = true;
		}
		else if (m_Repeaters.count(*id.begin()))
		{
			// Repeater123456 and Repeater0123456 are the same repeater
			std::cerr << m_Err << key << ": repeater " << *id.begin() << " has a Repeater line already" << std::endl;
			error = true;
		}
		else
			m_Repeaters[*id.begin()] = value;
	}
	else if (key.compare(0, 8, "Callsign") == 0)
	{
		std::string what;
		if (!AddRepeaterCallsign(m_Callsigns, key.substr(8), value, what))
		{
			std::cerr << m_Err << what << std::endl;
			error = true;
		}
	}
	else
		return false;
	return true;
}

bool CRepeaterIni::Finish(CConfigure &cfg)
{
	bool rval = false;
	// TGs = auto[,TS1|TS2]: every module with a talkgroup ([Modules] TG<M>), on TS2
	// unless named; a TG line of the module or of the number wins, as [MMDVM]
	if (!m_AutoTGs.empty())
	{
		std::string v;
		for (char c : m_AutoTGs)
			if (c != ' ')
				v += char(std::tolower((unsigned char)c));
		std::string ts = "TS2";
		if (v == "auto,ts1")
			ts = "TS1";
		else if (v != "auto" && v != "auto,ts2")
		{
			std::cerr << m_Err << "TGs = " << m_AutoTGs << ": only auto, auto,TS1 or auto,TS2 is known" << std::endl;
			rval = true;
			ts.clear();
		}
		if (!ts.empty())
		{
			for (char m : cfg.GetString(g_Keys.modules.modules))
			{
				const unsigned tg = cfg.GetModuleTG(m);
				const bool mapped = std::any_of(m_TGs.begin(), m_TGs.end(), [m](const auto &e) { return e.second[0] == m; });
				if (tg && !mapped && !m_TGs.count(tg))
					m_TGs[tg] = std::string(1, m) + "," + ts;
			}
		}
	}
	for (const auto &[tg, value] : m_TGs)
		cfg.Set(m_Prefix + "TG" + std::to_string(tg), value);
	for (const auto &[id, value] : m_Repeaters)
		cfg.Set(m_Prefix + "Repeater" + std::to_string(id), value);
	for (const auto &[id, value] : m_Callsigns)
		cfg.Set(m_Prefix + "Callsign" + std::to_string(id), value);
	return rval;
}

bool CRepeaterIni::Check(const CConfigure &cfg) const
{
	const std::string enable = m_Prefix + "Enable";
	if (!cfg.Contains(enable) || !cfg.GetBoolean(enable))
		return false;

	bool rval = false;
	std::string bad;
	std::set<uint32_t> ids;
	const std::string allowedIds = m_Prefix + "AllowedIds", allowedIps = m_Prefix + "AllowedIps";
	if (cfg.Contains(allowedIds) && !ParseIdList(cfg.GetString(allowedIds), ids, bad))
	{
		std::cerr << m_Err << "AllowedIds: " << bad << " is no DMR ID" << std::endl;
		rval = true;
	}
	if (cfg.Contains(allowedIps) && !ParseIpv4List(cfg.GetString(allowedIps), ids, bad))
	{
		std::cerr << m_Err << "AllowedIps: " << bad << " is no IPv4 address" << std::endl;
		rval = true;
	}
	for (const auto &t : m_BadTGs)
	{
		std::cerr << m_Err << t << ": a TG is <Module>[,TS1|TS2] with a configured module" << std::endl;
		rval = true;
	}
	// a repeater's static TGs must be in the TG map
	for (const auto &[id, value] : m_Repeaters)
	{
		std::vector<uint32_t> list;
		if (!ParseRepeaterStatics(value, list, bad))
		{
			std::cerr << m_Err << "Repeater" << id << ": " << bad << " does not fit TS1=<tg>[,<tg>];TS2=<tg>[,<tg>]" << std::endl;
			rval = true;
			continue;
		}
		for (uint32_t tg : list)
			if (!m_TGs.count(tg))
			{
				std::cerr << m_Err << "Repeater" << id << ": TG" << tg << " is not in the TG map (TG<n> or TGs = auto)" << std::endl;
				rval = true;
			}
	}
	return rval;
}

RPT_NS_END
