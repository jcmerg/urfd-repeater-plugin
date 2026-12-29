// The callsign of a repeater: a configured one, its own one (Hytera RDAC), else one for an
// ID that is not in the DMR ID database
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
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

// a configured callsign or a repeater's own one (Hytera RDAC) as an urfd callsign: trimmed and upper-cased,
// 3 to 7 letters and digits, at least one digit, not three digits first, at most
// 3 letters after the last digit (urfd cuts N0CALL to N0CAL); else nothing
std::optional<std::string> RepeaterCallsignFromVendor(const std::string &text);

// one line Callsign<idText> = value into byId. False, with the error text, on an ID that is not 1 to 4294967295,
// a value that is no such callsign, or an ID already there (Callsign123456 and Callsign0123456 are the same)
bool AddRepeaterCallsign(std::map<uint32_t, std::string> &byId, const std::string &idText, const std::string &value,
                         std::string &error);

RPT_NS_END
