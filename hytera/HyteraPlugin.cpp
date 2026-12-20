// HyteraPlugin -- Hytera IP Multi-Site repeaters as an urfd plugin: [Hytera] in urfd.ini,
// the protocol, and its commands on the admin socket
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later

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

#include "hytera/HyteraConfig.h"
#include "hytera/HyteraConst.h"
#include "hytera/HyteraProtocol.h"

RPT_NS_BEGIN

class CHyteraPlugin : public CPlugin
{
public:
	const char *GetName(void) const override        { return HYTERA_NAME; }
	const char *GetDescription(void) const override { return "Hytera IP Multi-Site repeaters"; }
	const char *GetType(void) const override        { return "HYT"; }
	uint16_t GetPort(void) const override           { return uint16_t(g_Configure.GetUnsigned(HyteraKeys::port)); }
	bool HasIPv4(void) const override               { return true; }
	bool HasIPv6(void) const override               { return false; }

	bool IsEnabled(void) const override
	{
		return g_Configure.Contains(HyteraKeys::enable) && g_Configure.GetBoolean(HyteraKeys::enable);
	}

	std::unique_ptr<CProtocol> CreateProtocol(void) override
	{
		return std::unique_ptr<CProtocol>(new CHyteraProtocol);
	}

	bool Configure(CConfigure &cfg, const CIniSection &section) override;
	void Reload(CProtocol *proto) override
	{
		if (proto)
			static_cast<CHyteraProtocol *>(proto)->Reload();
	}
	bool AdminCommand(CProtocol *proto, const std::string &command, const nlohmann::json &cmd, nlohmann::json &result) override;
	void AdminStatus(CProtocol *proto, nlohmann::json &status) override;
	void AdminMappings(CProtocol *proto, nlohmann::json &mappings) override;
	nlohmann::json AdminUi(void) const override;
};

RPT_NS_END

URFD_PLUGIN(RPT_NS::CHyteraPlugin)

RPT_NS_BEGIN

////////////////////////////////////////////////////////////////////////////////////////
// [Hytera]

bool CHyteraPlugin::Configure(CConfigure &cfg, const CIniSection &section)
{
	const std::string err = std::string("ERROR: [") + HYTERA_NAME + "] ";
	bool rval = false;
	CRepeaterIni ini(HYTERA_PREFIX, HYTERA_NAME);
	std::map<uint32_t, SHyteraIdentity> identities;	// by IP

	cfg.Set(HyteraKeys::enable, false);
	cfg.Set(HyteraKeys::port, unsigned(DEFAULT_P2P_PORT));
	cfg.Set(HyteraKeys::maxrepeaters, 16u);
	cfg.Set(HyteraKeys::colourcode, 1u);
	ini.SetDefaults(cfg);

	for (const auto &[key, value] : section)
	{
		if (key == "Enable")
			cfg.Set(HyteraKeys::enable, IS_TRUE(value[0]));
		else if (key == "Port")
			cfg.Set(HyteraKeys::port, CConfigure::ParseUnsigned(value, "Hytera Port", 1024, 65534, DEFAULT_P2P_PORT));
		else if (key == "MaxRepeaters")
			cfg.Set(HyteraKeys::maxrepeaters, CConfigure::ParseUnsigned(value, "Hytera MaxRepeaters", 1, 256, 16));
		// deviation from RYSEN's [HYTERA] stanzas: the colour code of what goes to a repeater before it has
		// transmitted (RYSEN sends colour code 1 always)
		else if (key == "ColourCode")
		{
			uint8_t cc = 1;
			if (ParseColourCode(value, cc))
				cfg.Set(HyteraKeys::colourcode, unsigned(cc));
			else
			{
				std::cerr << err << "ColourCode: " << value << " is not a colour code 0-15" << std::endl;
				rval = true;
			}
		}
		else if (key.compare(0, 8, "Identity") == 0)
		{
			std::string error;
			if (!AddIdentity(identities, key.substr(8), value, error))
			{
				std::cerr << err << error << std::endl;
				rval = true;
			}
		}
		else if (!ini.Key(cfg, key, value, rval))
			std::cerr << "WARNING: [" << HYTERA_NAME << "] " << key << " is no setting; ignored" << std::endl;
	}
	cfg.Set(HyteraKeys::identities, IdentitiesText(identities));
	if (ini.Finish(cfg))
		rval = true;

	if (!cfg.GetBoolean(HyteraKeys::enable))
		return rval;

	// P2P on Port, the DMR and RDAC ports of the pairs above it
	const unsigned port = cfg.GetUnsigned(HyteraKeys::port), max = cfg.GetUnsigned(HyteraKeys::maxrepeaters);
	if (!HyteraPortsFit(port, max))
	{
		std::cerr << err << "Port: the service ports run from Port+1 to Port+2*MaxRepeaters, " << port + 2 * max
			<< " is beyond 65535; lower Port or MaxRepeaters" << std::endl;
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
	for (const auto &r : static_cast<CHyteraProtocol *>(proto)->GetRepeaters())
		rows.push_back({
			{"id", r.id},
			{"callsign", r.callsign},
			{"ip", r.ip},
			{"p2p_port", r.p2pPort},
			{"dmr_port", r.dmrPort},
			{"rdac_port", r.rdacPort},
			{"since", r.since},
			{"last_keepalive", r.lastKeepalive},
			{"mode", r.mode},
			{"model", r.model},
			{"hardware", r.hardware},
			{"firmware", r.firmware},
			{"serial", r.serial},
			{"rdac_callsign", r.rdacCallsign},
			{"tx_mhz", r.txMhz},
			{"rx_mhz", r.rxMhz},
			{"rssi_ts1", r.rssiTs1},
			{"rssi_ts2", r.rssiTs2},
			{"ts1", r.ts1},
			{"ts2", r.ts2},
			{"colour_code", r.colourCode},
			{"colour_code_source", r.colourCodeSource}
		});
	return rows;
}
}	// namespace

bool CHyteraPlugin::AdminCommand(CProtocol *proto, const std::string &command, const nlohmann::json &cmd, nlohmann::json &result)
{
	if (command == "hytera_list")
		result = {{"status", "ok"}, {"repeaters", RepeaterRows(proto)}};
	else if (command == "hytera_drop")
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
			result = {{"status", "error"}, {"message", "Hytera protocol not active"}};
		else if (!static_cast<CHyteraProtocol *>(proto)->Drop(id))
			result = {{"status", "error"}, {"message", "repeater " + std::to_string(id) + " is not registered"}};
		else
			result = {{"status", "ok"}, {"message", "repeater " + std::to_string(id) + " removed, it registers again on its own"}};
	}
	else
		return false;
	return true;
}

void CHyteraPlugin::AdminStatus(CProtocol *proto, nlohmann::json &status)
{
	status["hytera_active"] = (proto != nullptr);
	status["hytera_version"] = REPEATER_PLUGIN_VERSION;
	status["hytera_repeaters"] = RepeaterRows(proto);
}

void CHyteraPlugin::AdminMappings(CProtocol *proto, nlohmann::json &mappings)
{
	if (!proto)
		return;
	for (const auto &m : static_cast<CHyteraProtocol *>(proto)->GetTGMap().GetAllMappings())
		mappings.push_back({
			{"protocol", "hytera"},
			{"tg", m.tg},
			{"module", std::string(1, m.module)},
			{"ts", m.timeslot},
			{"static", m.is_static},
			{"primary", m.is_primary},
			{"remaining", m.remainingSeconds}
		});
}

// the admin page: the registered repeaters, each with a button that drops it
nlohmann::json CHyteraPlugin::AdminUi(void) const
{
	return nlohmann::json::array({
		{
			{"id", "repeaters"},
			{"title", "Hytera repeaters"},
			{"list", {{"command", "hytera_list"}, {"rows", "repeaters"}, {"empty", "No Hytera repeaters registered"}}},
			{"columns", nlohmann::json::array({
				{{"key", "id"}, {"label", "ID"}},
				{{"key", "callsign"}, {"label", "Callsign"}},
				{{"key", "ip"}, {"label", "IP"}},
				{{"key", "mode"}, {"label", "Mode"}},
				{{"key", "model"}, {"label", "Model"}},
				{{"key", "firmware"}, {"label", "Firmware"}},
				{{"key", "tx_mhz"}, {"label", "TX MHz"}},
				{{"key", "rx_mhz"}, {"label", "RX MHz"}},
				{{"key", "rssi_ts1"}, {"label", "RSSI TS1"}},
				{{"key", "rssi_ts2"}, {"label", "RSSI TS2"}},
				{{"key", "ts1"}, {"label", "TS1"}},
				{{"key", "ts2"}, {"label", "TS2"}},
				{{"key", "colour_code"}, {"label", "CC"}},
				{{"key", "since"}, {"label", "Since"}, {"format", "time"}},
				{{"key", "last_keepalive"}, {"label", "Last keep-alive"}, {"format", "time"}}
			})},
			{"remove", {{"command", "hytera_drop"}, {"key", "id"}, {"arg", "id"}}}
		}
	});
}

RPT_NS_END
