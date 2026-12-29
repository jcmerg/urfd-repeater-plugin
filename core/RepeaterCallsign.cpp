// The callsign of a repeater: a configured one, its own one (Hytera RDAC), else one for an
// ID that is not in the DMR ID database
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#include "core/RepeaterCallsign.h"

#include <algorithm>
#include <cctype>
#include <set>

#include "core/RepeaterConfig.h"

RPT_NS_BEGIN

std::string RepeaterCallsignText(uint32_t id)
{
    const std::string digits = std::to_string(id);
    // readable while the whole id fits
    if (3 + digits.size() <= REPEATER_CALLSIGN_MAX)
        return "RPT" + digits;
    if (1 + digits.size() <= REPEATER_CALLSIGN_MAX)
        return "R" + digits;
    // 7 characters: a leading letter (not R, the readable forms have it), id / 10 in
    // that letter and 5 base36 digits, the last decimal digit of the id last (urfd
    // cuts a callsign that ends in more than 3 letters)
    static const char b36[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    std::string text(REPEATER_CALLSIGN_MAX, '0');
    text[6] = char('0' + id % 10);
    uint32_t q = id / 10;   // at most 429496729 < 8 * 36^5
    for (int i = 5; i >= 1; i--)
    {
        text[i] = b36[q % 36];
        q /= 36;
    }
    text[0] = char('S' + q);   // q <= 7: S .. Z
    return text;
}

std::optional<std::string> RepeaterCallsignFromVendor(const std::string &text)
{
    const std::string cs = Upper(Trim(text));
    if (cs.size() < 3 || cs.size() > REPEATER_CALLSIGN_MAX)
        return std::nullopt;
    if (!std::all_of(cs.begin(), cs.end(), [](unsigned char c) { return std::isdigit(c) || (c >= 'A' && c <= 'Z'); }))
        return std::nullopt;
    // urfd's CCallsign::IsValid: the first three not all digits
    if (AllDigits(cs.substr(0, 3)))
        return std::nullopt;
    // urfd's SetCallsign keeps 3 letters after the last digit
    const size_t last = cs.find_last_of("0123456789");
    if (last == std::string::npos || cs.size() - 1 - last > 3)
        return std::nullopt;
    return cs;
}

bool AddRepeaterCallsign(std::map<uint32_t, std::string> &byId, const std::string &idText, const std::string &value,
                         std::string &error)
{
    std::set<uint32_t> ids;
    std::string bad;
    if (!AllDigits(Trim(idText)) || !ParseIdList(idText, ids, bad))
    {
        error = "Callsign" + idText + ": a repeater's callsign is Callsign<id> with its DMR ID, 1 to 4294967295";
        return false;
    }
    const uint32_t id = *ids.begin();
    const auto cs = RepeaterCallsignFromVendor(value);
    if (!cs)
    {
        error = "Callsign" + idText + ": " + value + " is no callsign: 3 to 7 letters and digits, not three digits "
                "first, at most 3 letters after the last digit";
        return false;
    }
    if (!byId.emplace(id, *cs).second)
    {
        error = "Callsign" + idText + ": repeater " + std::to_string(id) + " has a callsign already";
        return false;
    }
    return true;
}

RPT_NS_END
