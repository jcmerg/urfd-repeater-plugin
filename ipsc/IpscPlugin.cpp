// IpscPlugin -- Motorola IPSC repeaters as an urfd plugin: [IPSC] in urfd.ini,
// the protocol, and its commands on the admin socket
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <cctype>
#include <iostream>
#include <map>
#include <set>
#include <vector>

#include "Reflector.h"
#include "Global.h"
#include "Plugin.h"
#include "core/Version.h"

#include "ipsc/IpscAuth.h"
#include "ipsc/IpscConfig.h"
#include "ipsc/IpscProtocol.h"

RPT_NS_BEGIN

class CIpscPlugin : public CPlugin
{
public:
	const char *GetName(void) const override        { return IPSC_NAME; }
	const char *GetDescription(void) const override { return "Motorola IPSC repeaters"; }
	const char *GetType(void) const override        { return "IPS"; }
	uint16_t GetPort(void) const override           { return uint16_t(g_Configure.GetUnsigned(IpscKeys::port)); }
	bool HasIPv4(void) const override               { return true; }
	bool HasIPv6(void) const override               { return false; }

	bool IsEnabled(void) const override
	{
		return g_Configure.Contains(IpscKeys::enable) && g_Configure.GetBoolean(IpscKeys::enable);
	}

	std::unique_ptr<CProtocol> CreateProtocol(void) override
	{
		return std::unique_ptr<CProtocol>(new CIpscProtocol);
	}

	bool Configure(CConfigure &cfg, const CIniSection &section) override;
	void Reload(CProtocol *proto) override
	{
		if (proto)
			static_cast<CIpscProtocol *>(proto)->Reload();
	}
	bool AdminCommand(CProtocol *proto, const std::string &command, const nlohmann::json &cmd, nlohmann::json &result) override;
	void AdminStatus(CProtocol *proto, nlohmann::json &status) override;
	void AdminMappings(CProtocol *proto, nlohmann::json &mappings) override;
	nlohmann::json AdminUi(void) const override;
};

RPT_NS_END

URFD_PLUGIN(RPT_NS::CIpscPlugin)

RPT_NS_BEGIN

////////////////////////////////////////////////////////////////////////////////////////
// [IPSC]

namespace
{
bool AllDigits(const std::string &s, size_t maxLen)
{
	return !s.empty() && s.size() <= maxLen && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

std::string Upper(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::toupper(c)); });
	return s;
}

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

bool CIpscPlugin::Configure(CConfigure &cfg, const CIniSection &section)
{
	const std::string err = std::string("ERROR: [") + IPSC_NAME + "] ";
	bool rval = false;

	cfg.Set(IpscKeys::enable, false);
	cfg.Set(IpscKeys::port, 56002u);
	cfg.Set(IpscKeys::requireauth, true);
	cfg.Set(IpscKeys::katimeout, 60u);
	// deviation from ipsc_master.py: MAX_PEERS defaults to 1 there; one master here serves many repeaters (star topology)
	cfg.Set(IpscKeys::maxrepeaters, 64u);
	cfg.Set(IpscKeys::tsprefer, false);
	cfg.Set(IpscKeys::talkeralias, true);
	cfg.Set(IpscKeys::dyntimeout, unsigned(DMRMMDVM_DYNAMIC_TIMEOUT));
	cfg.Set(IpscKeys::debug, false);

	std::string autoTGs;
	std::map<uint32_t, std::string> tgs;	// TG<n> = <Module>[,TS<1|2>]
	std::map<uint32_t, std::string> repeaters;	// Repeater<id> = TS1=..;TS2=..
	std::vector<std::string> badTGs;	// checked when the protocol is on

	for (const auto &[key, value] : section)
	{
		if (key == "Enable")
			cfg.Set(IpscKeys::enable, IS_TRUE(value[0]));
		else if (key == "Port")
			cfg.Set(IpscKeys::port, CConfigure::ParseUnsigned(value, "IPSC Port", 1024, 65535, 56002));
		else if (key == "MasterId")
		{
			// no default: 0 (a wrong value) leaves it unset, which the check below reports
			const unsigned id = CConfigure::ParseUnsigned(value, "IPSC MasterId", 1, 4294967295u, 0);
			if (id)
				cfg.Set(IpscKeys::masterid, id);
		}
		else if (key == "AuthKey")
			cfg.Set(IpscKeys::authkey, value);
		else if (key == "RequireAuth")
			cfg.Set(IpscKeys::requireauth, IS_TRUE(value[0]));
		else if (key == "AllowedIds")
			cfg.Set(IpscKeys::allowedids, value);
		else if (key == "AllowedIps")
			cfg.Set(IpscKeys::allowedips, value);
		else if (key == "KeepaliveTimeout")
			cfg.Set(IpscKeys::katimeout, CConfigure::ParseUnsigned(value, "IPSC KeepaliveTimeout", 10, 600, 60));
		else if (key == "MaxRepeaters")
			cfg.Set(IpscKeys::maxrepeaters, CConfigure::ParseUnsigned(value, "IPSC MaxRepeaters", 1, 1024, 64));
		else if (key == "TsPreferCallInfo")
			cfg.Set(IpscKeys::tsprefer, IS_TRUE(value[0]));
		else if (key == "TalkerAlias")
			cfg.Set(IpscKeys::talkeralias, IS_TRUE(value[0]));
		else if (key == "DynamicTimeout")	// minutes, 0 = never, as [MMDVM]
			cfg.Set(IpscKeys::dyntimeout, CConfigure::ParseUnsigned(value, "IPSC DynamicTimeout", 0, 1440, DMRMMDVM_DYNAMIC_TIMEOUT));
		else if (key == "FallbackDmrId")
			cfg.Set(IpscKeys::fallbackid, CConfigure::ParseUnsigned(value, "IPSC FallbackDmrId", 0, 999999999, 0));
		else if (key == "BlockProtocols")
			cfg.Set(IpscKeys::blockprotos, value);
		else if (key == "Debug")
			cfg.Set(IpscKeys::debug, IS_TRUE(value[0]));
		else if (key == "TGs")
			autoTGs = value;
		else if (key.compare(0, 2, "TG") == 0)
		{
			const std::string n = key.substr(2);
			if (!AllDigits(n, 8) || std::stoul(n) == 0)
			{
				std::cerr << err << key << ": a TG has 1 to 8 digits" << std::endl;
				rval = true;
			}
			else if (!IsTGValue(cfg, value))
				badTGs.push_back(key + " = " + value);
			else
				tgs[uint32_t(std::stoul(n))] = std::string(1, value[0]) + (value.size() > 1 ? Upper(value.substr(1)) : std::string());
		}
		else if (key.compare(0, 8, "Repeater") == 0)
		{
			std::set<uint32_t> id;
			std::string bad;
			if (!ParseIdList(key.substr(8), id, bad) || id.size() != 1)
			{
				std::cerr << err << key << ": a repeater is Repeater<id> with its DMR ID" << std::endl;
				rval = true;
			}
			else
				repeaters[*id.begin()] = value;
		}
		else
			std::cerr << "WARNING: [" << IPSC_NAME << "] " << key << " is no setting; ignored" << std::endl;
	}

	// TGs = auto[,TS1|TS2]: every module with a talkgroup ([Modules] TG<M>), on TS2
	// unless named; a TG line of the module or of the number wins, as [MMDVM]
	if (!autoTGs.empty())
	{
		std::string v;
		for (char c : autoTGs)
			if (c != ' ')
				v += char(std::tolower((unsigned char)c));
		std::string ts = "TS2";
		if (v == "auto,ts1")
			ts = "TS1";
		else if (v != "auto" && v != "auto,ts2")
		{
			std::cerr << err << "TGs = " << autoTGs << ": only auto, auto,TS1 or auto,TS2 is known" << std::endl;
			rval = true;
			ts.clear();
		}
		if (!ts.empty())
		{
			for (char m : cfg.GetString(g_Keys.modules.modules))
			{
				const unsigned tg = cfg.GetModuleTG(m);
				const bool mapped = std::any_of(tgs.begin(), tgs.end(), [m](const auto &e) { return e.second[0] == m; });
				if (tg && !mapped && !tgs.count(tg))
					tgs[tg] = std::string(1, m) + "," + ts;
			}
		}
	}
	for (const auto &[tg, value] : tgs)
		cfg.Set(IpscKeys::tg + std::to_string(tg), value);
	for (const auto &[id, value] : repeaters)
		cfg.Set(IpscKeys::repeater + std::to_string(id), value);

	if (!cfg.GetBoolean(IpscKeys::enable))
		return rval;

	// the master ID the repeaters register with, not one of theirs
	if (!cfg.Contains(IpscKeys::masterid))
	{
		std::cerr << err << "MasterId is needed: the DMR ID of the IPSC master, 1 to 4294967295" << std::endl;
		rval = true;
	}
	// no key is no authentication, which takes RequireAuth = false, as [MMDVM] refuses to start without
	const std::string key = cfg.Contains(IpscKeys::authkey) ? cfg.GetString(IpscKeys::authkey) : std::string();
	std::array<uint8_t, 20> k;
	if (!key.empty() && !CIpscAuth::ParseKey(key, k))
	{
		std::cerr << err << "AuthKey: up to 40 hex digits" << std::endl;
		rval = true;
	}
	if (key.empty() && cfg.GetBoolean(IpscKeys::requireauth))
	{
		std::cerr << err << "no AuthKey: set one (the repeaters' IPSC authentication key), or RequireAuth = false to let repeaters in without" << std::endl;
		rval = true;
	}
	std::string bad;
	std::set<uint32_t> ids;
	if (cfg.Contains(IpscKeys::allowedids) && !ParseIdList(cfg.GetString(IpscKeys::allowedids), ids, bad))
	{
		std::cerr << err << "AllowedIds: " << bad << " is no DMR ID" << std::endl;
		rval = true;
	}
	if (cfg.Contains(IpscKeys::allowedips) && !ParseIpv4List(cfg.GetString(IpscKeys::allowedips), ids, bad))
	{
		std::cerr << err << "AllowedIps: " << bad << " is no IPv4 address" << std::endl;
		rval = true;
	}
	for (const auto &t : badTGs)
	{
		std::cerr << err << t << ": a TG is <Module>[,TS1|TS2] with a configured module" << std::endl;
		rval = true;
	}
	// a repeater's static TGs must be in the TG map
	for (const auto &[id, value] : repeaters)
	{
		std::vector<uint32_t> list;
		if (!ParseRepeaterStatics(value, list, bad))
		{
			std::cerr << err << "Repeater" << id << ": " << bad << " does not fit TS1=<tg>[,<tg>];TS2=<tg>[,<tg>]" << std::endl;
			rval = true;
			continue;
		}
		for (uint32_t tg : list)
			if (!tgs.count(tg))
			{
				std::cerr << err << "Repeater" << id << ": TG" << tg << " is not in the TG map (TG<n> or TGs = auto)" << std::endl;
				rval = true;
			}
	}
	return rval;
}

////////////////////////////////////////////////////////////////////////////////////////
// admin socket: the repeaters

namespace
{
nlohmann::json RepeaterRows(CProtocol *proto)
{
	nlohmann::json rows = nlohmann::json::array();
	if (!proto)
		return rows;
	for (const auto &r : static_cast<CIpscProtocol *>(proto)->GetRepeaters())
		rows.push_back({
			{"id", r.id},
			{"callsign", r.callsign},
			{"ip", r.ip},
			{"port", r.port},
			{"since", r.since},
			{"last_keepalive", r.lastKeepalive},
			{"mode", r.mode},
			{"software", r.software},
			{"slots", r.slots},
			{"flags", r.flags},
			{"protocol", r.protocol},
			{"ts1", r.ts1},
			{"ts2", r.ts2}
		});
	return rows;
}
}	// namespace

bool CIpscPlugin::AdminCommand(CProtocol *proto, const std::string &command, const nlohmann::json &cmd, nlohmann::json &result)
{
	if (command == "ipsc_list")
		result = {{"status", "ok"}, {"repeaters", RepeaterRows(proto)}};
	else if (command == "ipsc_drop")
	{
		// the DMR ID as a number or as text
		uint32_t id = 0;
		if (cmd.contains("id") && cmd["id"].is_number_unsigned() && cmd["id"].get<uint64_t>() <= 4294967295u)
			id = uint32_t(cmd["id"].get<uint64_t>());
		else if (cmd.contains("id") && cmd["id"].is_string() && AllDigits(cmd["id"].get<std::string>(), 10) && std::stoull(cmd["id"].get<std::string>()) <= 4294967295u)
			id = uint32_t(std::stoull(cmd["id"].get<std::string>()));
		if (!id)
			result = {{"status", "error"}, {"message", "missing or invalid field: id (the repeater's DMR ID)"}};
		else if (!proto)
			result = {{"status", "error"}, {"message", "IPSC protocol not active"}};
		else if (!static_cast<CIpscProtocol *>(proto)->Drop(id))
			result = {{"status", "error"}, {"message", "repeater " + std::to_string(id) + " is not registered"}};
		else
			result = {{"status", "ok"}, {"message", "repeater " + std::to_string(id) + " removed, it registers again on its own"}};
	}
	else
		return false;
	return true;
}

void CIpscPlugin::AdminStatus(CProtocol *proto, nlohmann::json &status)
{
	status["ipsc_active"] = (proto != nullptr);
	status["ipsc_version"] = REPEATER_PLUGIN_VERSION;
	status["ipsc_repeaters"] = RepeaterRows(proto);
}

void CIpscPlugin::AdminMappings(CProtocol *proto, nlohmann::json &mappings)
{
	if (!proto)
		return;
	for (const auto &m : static_cast<CIpscProtocol *>(proto)->GetTGMap().GetAllMappings())
		mappings.push_back({
			{"protocol", "ipsc"},
			{"tg", m.tg},
			{"module", std::string(1, m.module)},
			{"ts", m.timeslot},
			{"static", m.is_static},
			{"primary", m.is_primary},
			{"remaining", m.remainingSeconds}
		});
}

// the admin page: the registered repeaters, each with a button that drops it
nlohmann::json CIpscPlugin::AdminUi(void) const
{
	return nlohmann::json::array({
		{
			{"id", "repeaters"},
			{"title", "IPSC repeaters"},
			{"list", {{"command", "ipsc_list"}, {"rows", "repeaters"}, {"empty", "No IPSC repeaters registered"}}},
			{"columns", nlohmann::json::array({
				{{"key", "id"}, {"label", "ID"}},
				{{"key", "callsign"}, {"label", "Callsign"}},
				{{"key", "ip"}, {"label", "IP"}},
				{{"key", "port"}, {"label", "Port"}},
				{{"key", "mode"}, {"label", "Mode"}},
				{{"key", "software"}, {"label", "Version"}},
				{{"key", "ts1"}, {"label", "TS1"}},
				{{"key", "ts2"}, {"label", "TS2"}},
				{{"key", "since"}, {"label", "Since"}, {"format", "time"}},
				{{"key", "last_keepalive"}, {"label", "Last keep-alive"}, {"format", "time"}}
			})},
			{"remove", {{"command", "ipsc_drop"}, {"key", "id"}, {"arg", "id"}}}
		}
	});
}

RPT_NS_END
