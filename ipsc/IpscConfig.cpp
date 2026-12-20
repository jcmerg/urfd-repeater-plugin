// The colour code keys of the [IPSC] section, without urfd
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#include "ipsc/IpscConfig.h"

#include <set>
#include <sstream>

#include "core/RepeaterConfig.h"

RPT_NS_BEGIN

bool AddColourCodeOverride(std::map<uint32_t, uint8_t> &byId, const std::string &idText, const std::string &value,
                           std::string &error)
{
    std::set<uint32_t> ids;
    std::string bad;
    if (!AllDigits(Trim(idText)) || !ParseIdList(Trim(idText), ids, bad) || ids.size() != 1)
    {
        error = "ColourCode" + idText + ": a colour code override is ColourCode<id> with the repeater's DMR ID, 1 to "
                "4294967295";
        return false;
    }
    const uint32_t id = *ids.begin();
    uint8_t cc = 0;
    if (!ParseColourCode(value, cc))
    {
        error = "ColourCode" + idText + ": " + value + " is not a colour code 0 to 15";
        return false;
    }
    if (byId.count(id))
    {
        error = "ColourCode" + idText + ": repeater " + std::to_string(id) + " has a colour code already";
        return false;
    }
    byId[id] = cc;
    return true;
}

std::string ColourCodesText(const std::map<uint32_t, uint8_t> &byId)
{
    std::string out;
    for (const auto &kv : byId)
    {
        if (!out.empty())
            out += ';';
        out += std::to_string(kv.first) + "=" + std::to_string(unsigned(kv.second));
    }
    return out;
}

bool ParseColourCodesText(const std::string &text, std::map<uint32_t, uint8_t> &byId)
{
    byId.clear();
    std::stringstream ss(text);
    std::string item, error;
    while (std::getline(ss, item, ';'))
    {
        if (Trim(item).empty())
            continue;
        const auto eq = item.find('=');
        if (eq == std::string::npos || !AddColourCodeOverride(byId, item.substr(0, eq), item.substr(eq + 1), error))
            return false;
    }
    return true;
}

RPT_NS_END
