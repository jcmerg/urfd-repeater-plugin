// The colour code keys of the [IPSC] section, without urfd
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#pragma once

#include <cstdint>
#include <map>
#include <string>

#include "core/ColourCode.h"
#include "core/Ns.h"

RPT_NS_BEGIN

// deviation from RYSEN's [IPSC] section: ColourCode = <n> is the colour code of what goes to a repeater before
// one is learned from it (ParseColourCode of core/ColourCode), ColourCode<id> = <n> fixes the colour code of
// repeater <id> over a learned one. RYSEN sends colour code 1 always
//
// one line ColourCode<idText> = value into byId. False, with the error text, on an ID that is not 1 to 4294967295,
// a value that is not 0 to 15, or an ID already there (ColourCode123456 and ColourCode0123456 are the same)
bool AddColourCodeOverride(std::map<uint32_t, uint8_t> &byId, const std::string &idText, const std::string &value,
                           std::string &error);

// the overrides as one configuration value ("<id>=<n>;..."), and back
std::string ColourCodesText(const std::map<uint32_t, uint8_t> &byId);
bool ParseColourCodesText(const std::string &text, std::map<uint32_t, uint8_t> &byId);

RPT_NS_END
