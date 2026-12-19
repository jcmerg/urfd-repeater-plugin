// The lists and per-repeater options of the [IPSC] and [Hytera] sections, without urfd
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#include "core/RepeaterConfig.h"

#include <algorithm>
#include <cctype>
#include <sstream>

RPT_NS_BEGIN

std::string Trim(const std::string &s)
{
    const auto b = s.find_first_not_of(" \t");
    if (b == std::string::npos)
        return std::string();
    return s.substr(b, s.find_last_not_of(" \t") - b + 1);
}

std::string Upper(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::toupper(c)); });
    return s;
}

bool AllDigits(const std::string &s, size_t maxLen)
{
    return !s.empty() && s.size() <= maxLen && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

namespace
{
// a decimal number from 1 to max
bool Number(const std::string &s, unsigned long long max, uint32_t &v)
{
    if (!AllDigits(s) || s.size() > 10)
        return false;
    const unsigned long long n = std::stoull(s);
    if (n < 1 || n > max)
        return false;
    v = uint32_t(n);
    return true;
}

// the entries of a comma list, trimmed; an empty text has none
std::vector<std::string> Items(const std::string &text, char sep)
{
    std::vector<std::string> out;
    if (Trim(text).empty())
        return out;
    std::stringstream ss(text);
    std::string item;
    while (std::getline(ss, item, sep))
        out.push_back(Trim(item));
    if (!text.empty() && text.back() == sep)
        out.push_back(std::string());   // a trailing separator is an empty entry
    return out;
}
}   // namespace

bool ParseIdList(const std::string &text, std::set<uint32_t> &out, std::string &bad)
{
    out.clear();
    for (const auto &item : Items(text, ','))
    {
        uint32_t id;
        if (!Number(item, 4294967295ULL, id))
        {
            bad = item;
            return false;
        }
        out.insert(id);
    }
    return true;
}

bool ParseIpv4List(const std::string &text, std::set<uint32_t> &out, std::string &bad)
{
    out.clear();
    for (const auto &item : Items(text, ','))
    {
        // four decimal octets, no leading zeros beyond a single 0
        std::stringstream ss(item);
        std::string part;
        uint32_t ip = 0;
        int n = 0;
        bool ok = true;
        while (ok && std::getline(ss, part, '.'))
        {
            ok = AllDigits(part) && part.size() <= 3 && !(part.size() > 1 && part[0] == '0') && std::stoul(part) <= 255;
            if (ok)
                ip = ip << 8 | uint32_t(std::stoul(part));
            n++;
        }
        if (!ok || n != 4 || item.back() == '.')
        {
            bad = item;
            return false;
        }
        out.insert(ip);
    }
    return true;
}

bool ParseRepeaterStatics(const std::string &text, std::vector<uint32_t> &tgs, std::string &bad)
{
    tgs.clear();
    for (const auto &item : Items(text, ';'))
    {
        if (item.empty())
            continue;   // "TS1=9001;" ends with a separator
        const auto eq = item.find('=');
        const std::string key = Upper(eq == std::string::npos ? item : Trim(item.substr(0, eq)));
        if (eq == std::string::npos || (key != "TS1" && key != "TS2"))
        {
            bad = item;
            return false;
        }
        const auto list = Items(item.substr(eq + 1), ',');
        if (list.empty())
        {
            bad = item;
            return false;
        }
        for (const auto &word : list)
        {
            uint32_t tg;
            if (!Number(word, 99999999ULL, tg))
            {
                bad = word.empty() ? item : word;
                return false;
            }
            tgs.push_back(tg);
        }
    }
    return true;
}

RPT_NS_END
