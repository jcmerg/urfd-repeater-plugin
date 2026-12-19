// What the vendor protocols of urfd share: addresses between urfd and the protocol code,
// the plugin's keys in g_Configure and the protocol clock
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#pragma once

#include <string>

#include "IP.h"

#include "core/Dmrd.h"
#include "core/Ns.h"

RPT_NS_BEGIN

// an IPv4 address of the protocol code (host order) as urfd's, and back
CIp ToIp(const SAddr &a);
SAddr ToAddr(const CIp &ip);

// a key of g_Configure, or def when it is not set
std::string ConfigString(const std::string &key);
bool ConfigBool(const std::string &key, bool def);
unsigned ConfigUnsigned(const std::string &key, unsigned def);

// seconds on the steady clock, the time of the protocol code
Clock SteadyNow(void);

RPT_NS_END
