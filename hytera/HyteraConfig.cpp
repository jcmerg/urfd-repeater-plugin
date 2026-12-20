// The Identity lines and the port range of the [Hytera] section, without urfd
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#include "hytera/HyteraConfig.h"

#include <set>
#include <sstream>
#include <vector>

#include "core/Dmrd.h"
#include "core/RepeaterConfig.h"

RPT_NS_BEGIN

namespace
{
constexpr uint32_t MAX_HYTERA_ID = 0xFFFFFF;
constexpr unsigned MAX_COLOUR_CODE = 15;

// "CC<n>", n 0 to 15 in one or two digits
bool ParseColourCodeFlag(const std::string &flag, uint8_t &cc)
{
    if (flag.size() < 3 || flag.size() > 4 || flag.compare(0, 2, "CC") != 0)
        return false;
    unsigned v = 0;
    for (size_t i = 2; i < flag.size(); i++)
    {
        if (flag[i] < '0' || flag[i] > '9')
            return false;
        v = v * 10 + unsigned(flag[i] - '0');
    }
    if (v > MAX_COLOUR_CODE)
        return false;
    cc = uint8_t(v);
    return true;
}

std::vector<std::string> Split(const std::string &text, char sep)
{
    std::vector<std::string> out;
    std::stringstream ss(text);
    std::string item;
    while (std::getline(ss, item, sep))
        out.push_back(Trim(item));
    if (!text.empty() && text.back() == sep)
        out.push_back(std::string());
    return out;
}
}   // namespace

bool ParseIdentity(const std::string &value, SHyteraIdentity &out, uint32_t &ip, std::string &bad)
{
    const auto parts = Split(value, ',');
    if (parts.empty() || parts[0].empty())
    {
        bad = value;
        return false;
    }
    std::set<uint32_t> ips;
    if (!ParseIpv4List(parts[0], ips, bad) || ips.size() != 1)
    {
        bad = parts[0];
        return false;
    }
    SHyteraIdentity id;
    id.hmtp = false;
    id.rdac = true;
    for (size_t i = 1; i < parts.size(); i++)
    {
        const std::string flag = Upper(parts[i]);
        uint8_t cc = 0;
        if (flag == "HMTP")
            id.hmtp = true;
        else if (flag == "NORDAC")
            id.rdac = false;
        else if (!id.colourCode && ParseColourCodeFlag(flag, cc))
            id.colourCode = cc;
        else
        {
            bad = parts[i];
            return false;
        }
    }
    if (id.hmtp)
        id.rdac = false;   // an HR106x without RDAC
    id.id = out.id;   // the caller's
    out = id;
    ip = *ips.begin();
    return true;
}

bool AddIdentity(std::map<uint32_t, SHyteraIdentity> &byIp, const std::string &idText, const std::string &value,
                 std::string &error)
{
    std::set<uint32_t> ids;
    std::string bad;
    if (!AllDigits(Trim(idText)) || !ParseIdList(Trim(idText), ids, bad) || ids.size() != 1 ||
        *ids.begin() > MAX_HYTERA_ID)
    {
        error = "Identity" + idText + ": an identity is Identity<id> with the repeater's DMR ID, 1 to 16777215";
        return false;
    }
    const uint32_t id = *ids.begin();
    SHyteraIdentity identity;
    uint32_t ip = 0;
    if (!ParseIdentity(value, identity, ip, bad))
    {
        error = "Identity" + idText + ": " + bad + " does not fit <ipv4>[,HMTP][,NORDAC][,CC<0-15>]";
        return false;
    }
    for (const auto &kv : byIp)
        if (kv.second.id == id)
        {
            error = "Identity" + idText + ": repeater " + std::to_string(id) + " has an identity already";
            return false;
        }
    if (byIp.count(ip))
    {
        error = "Identity" + idText + ": " + Ipv4Text(ip) + " is the address of repeater " +
                std::to_string(byIp.at(ip).id) + " already";
        return false;
    }
    identity.id = id;
    byIp[ip] = identity;
    return true;
}

std::string IdentitiesText(const std::map<uint32_t, SHyteraIdentity> &byIp)
{
    std::string out;
    for (const auto &kv : byIp)
    {
        if (!out.empty())
            out += ';';
        out += std::to_string(kv.second.id) + "=" + Ipv4Text(kv.first);
        if (kv.second.hmtp)
            out += ",HMTP";
        else if (!kv.second.rdac)
            out += ",NORDAC";
        if (kv.second.colourCode)
            out += ",CC" + std::to_string(unsigned(*kv.second.colourCode));
    }
    return out;
}

bool ParseIdentitiesText(const std::string &text, std::map<uint32_t, SHyteraIdentity> &byIp)
{
    byIp.clear();
    if (Trim(text).empty())
        return true;
    std::string error;
    for (const auto &item : Split(text, ';'))
    {
        const auto eq = item.find('=');
        if (eq == std::string::npos || !AddIdentity(byIp, item.substr(0, eq), item.substr(eq + 1), error))
            return false;
    }
    return true;
}

bool ParseColourCode(const std::string &value, uint8_t &cc)
{
    return ParseColourCodeFlag("CC" + Trim(value), cc);
}

bool HyteraPortsFit(unsigned port, unsigned maxRepeaters)
{
    return port + 2ul * maxRepeaters <= 65535ul;
}

RPT_NS_END
