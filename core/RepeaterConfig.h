// The lists and per-repeater options of the [IPSC] and [Hytera] sections, without urfd
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#pragma once

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "core/Ns.h"

RPT_NS_BEGIN

// the text helpers of the configuration: blanks and tabs off both ends; upper case;
// 1 to maxLen decimal digits and nothing else
std::string Trim(const std::string &s);
std::string Upper(std::string s);
bool AllDigits(const std::string &s, size_t maxLen = std::string::npos);

// "1234567, 123456": DMR IDs 1 to 4294967295, comma separated, blanks around them allowed.
// False on the first entry that is none, which goes to bad; an empty text is an empty set
bool ParseIdList(const std::string &text, std::set<uint32_t> &out, std::string &bad);

// "192.0.2.1, 198.51.100.7": dotted IPv4 addresses, in host order
bool ParseIpv4List(const std::string &text, std::set<uint32_t> &out, std::string &bad);

// "TS1=9001;TS2=9002,9003": the static TGs of a repeater, in the hotspot options syntax.
// Only TS1 and TS2 keys, TGs 1 to 99999999; false on the first part that does not fit (bad)
bool ParseRepeaterStatics(const std::string &text, std::vector<uint32_t> &tgs, std::string &bad);

RPT_NS_END
