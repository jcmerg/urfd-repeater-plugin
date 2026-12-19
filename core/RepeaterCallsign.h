// The callsign of a repeater that is not in the DMR ID database
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "core/Ns.h"

RPT_NS_BEGIN

// urfd keeps CALLSIGN_LEN-1 = 7 characters of a callsign; an 8th one would be its module
constexpr size_t REPEATER_CALLSIGN_MAX = 7;

// valid as an urfd callsign (letters and digits, not three digits first, at
// most 3 letters after the last digit) and unique per id:
//   RPT<id> for ids up to 4 digits, R<id> up to 6 digits, else
//   <S..Z><5 base36 digits><id % 10>: the letter and the base36 digits are id / 10
std::string RepeaterCallsignText(uint32_t id);

RPT_NS_END
