// IpscPlugin -- Motorola IPSC repeaters as an urfd plugin: [IPSC] in urfd.ini,
// the protocol, and its commands on the admin socket
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later

#include <array>
#include <cstdint>
#include <iostream>
#include <map>
#include <string>

#include "Reflector.h"
#include "Global.h"
#include "Plugin.h"
#include "core/RepeaterConfig.h"
#include "core/RepeaterIni.h"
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

bool CIpscPlugin::Configure(CConfigure &cfg, const CIniSection &section)
{
	const std::string err = std::string("ERROR: [") + IPSC_NAME + "] ";
	bool rval = false;
	CRepeaterIni ini(IPSC_PREFIX, IPSC_NAME);
	std::map<uint32_t, uint8_t> colourCodes;	// ColourCode<id>, by ID

	cfg.Set(IpscKeys::enable, false);
	cfg.Set(IpscKeys::port, 56002u);
	cfg.Set(IpscKeys::requireauth, true);
	// deviation from ipsc_master.py: MAX_PEERS defaults to 1 there; one master here serves many repeaters (star topology)
	cfg.Set(IpscKeys::maxrepeaters, 64u);
	cfg.Set(IpscKeys::tsprefer, false);
	cfg.Set(IpscKeys::colourcode, 1u);
	cfg.Set(IpscKeys::colourcodes, std::string());
	ini.SetDefaults(cfg);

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
		else if (key == "MaxRepeaters")
			cfg.Set(IpscKeys::maxrepeaters, CConfigure::ParseUnsigned(value, "IPSC MaxRepeaters", 1, 1024, 64));
		else if (key == "TsPreferCallInfo")
			cfg.Set(IpscKeys::tsprefer, IS_TRUE(value[0]));
		// deviation from RYSEN's [IPSC] section: the colour code of what goes to a repeater before one is
		// learned from it, and the colour code of one repeater over a learned one (RYSEN sends colour code 1)
		else if (key == "ColourCode")
		{
			uint8_t cc = 1;
			if (ParseColourCode(value, cc))
				cfg.Set(IpscKeys::colourcode, unsigned(cc));
			else
			{
				std::cerr << err << "ColourCode: " << value << " is not a colour code 0-15" << std::endl;
				rval = true;
			}
		}
		else if (key.compare(0, 10, "ColourCode") == 0)
		{
			std::string error;
			if (!AddColourCodeOverride(colourCodes, key.substr(10), value, error))
			{
				std::cerr << err << error << std::endl;
				rval = true;
			}
		}
		else if (!ini.Key(cfg, key, value, rval))
			std::cerr << "WARNING: [" << IPSC_NAME << "] " << key << " is no setting; ignored" << std::endl;
	}
	if (ini.Finish(cfg))
		rval = true;
	cfg.Set(IpscKeys::colourcodes, ColourCodesText(colourCodes));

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
	if (ini.Check(cfg))
		rval = true;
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
			{"ts2", r.ts2},
			{"colour_code", r.colourCode},
			{"colour_code_source", r.colourCodeSource}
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
				{{"key", "colour_code"}, {"label", "CC"}},
				{{"key", "since"}, {"label", "Since"}, {"format", "time"}},
				{{"key", "last_keepalive"}, {"label", "Last keep-alive"}, {"format", "time"}}
			})},
			{"remove", {{"command", "ipsc_drop"}, {"key", "id"}, {"arg", "id"}}}
		}
	});
}

RPT_NS_END
