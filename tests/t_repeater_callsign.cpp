#include "tests/check.h"

#include <cctype>
#include <set>
#include <string>

#include "core/RepeaterCallsign.h"

using namespace RPT_NS;

// urfd's CCallsign::IsValid and the suffix cut of SetCallsign, for a callsign without module
static bool ValidUrfd(const std::string &s)
{
    if (s.empty() || s.size() > REPEATER_CALLSIGN_MAX || s.size() < 3)
        return false;
    int num = 0;
    for (size_t i = 0; i < s.size(); i++)
    {
        const unsigned char c = (unsigned char)s[i];
        if (!(std::isdigit(c) || (c >= 'A' && c <= 'Z')))
            return false;
        if (i < 3 && std::isdigit(c))
            num++;
    }
    if (num == 3)
        return false;
    const size_t last = s.find_last_of("0123456789");
    return last != std::string::npos && s.size() - 1 - last <= 3;
}

// the id back from the compact form
static uint32_t Decode(const std::string &s)
{
    uint64_t q = uint64_t(s[0] - 'S');
    for (int i = 1; i <= 5; i++)
        q = q * 36 + uint64_t(std::isdigit((unsigned char)s[i]) ? s[i] - '0' : s[i] - 'A' + 10);
    return uint32_t(q * 10 + uint64_t(s[6] - '0'));
}

TEST(repeater_callsign_readable)
{
    CHECK_EQ(RepeaterCallsignText(1234), std::string("RPT1234"));
    CHECK_EQ(RepeaterCallsignText(123456), std::string("R123456"));
    CHECK(ValidUrfd(RepeaterCallsignText(1)));
    CHECK(ValidUrfd(RepeaterCallsignText(123456)));
}

TEST(repeater_callsign_compact)
{
    const std::string a = RepeaterCallsignText(1234567), b = RepeaterCallsignText(1234568);
    CHECK(a != b);
    CHECK(ValidUrfd(a));
    CHECK(ValidUrfd(b));
    CHECK_EQ(Decode(a), 1234567u);
    const std::string max = RepeaterCallsignText(4294967295u);
    CHECK(ValidUrfd(max));
    CHECK_EQ(max.size(), REPEATER_CALLSIGN_MAX);
    CHECK_EQ(Decode(max), 4294967295u);
    CHECK(ValidUrfd(RepeaterCallsignText(16776415)));
    CHECK_EQ(Decode(RepeaterCallsignText(1000000)), 1000000u);
}

TEST(repeater_callsign_unique)
{
    // every id up to 1.2 million distinct and valid, and samples across the whole range
    std::set<std::string> seen;
    bool ok = true;
    for (uint32_t id = 0; id < 1200000; id++)
    {
        const std::string s = RepeaterCallsignText(id);
        ok = ok && ValidUrfd(s) && seen.insert(s).second;
    }
    CHECK(ok);
    for (uint64_t id = 1000000; id <= 4294967295u; id += 9999991)
    {
        const std::string s = RepeaterCallsignText(uint32_t(id));
        ok = ok && ValidUrfd(s) && Decode(s) == uint32_t(id);
    }
    CHECK(ok);
}

TEST(callsign_from_vendor)
{
    const auto a = RepeaterCallsignFromVendor("q0apa");
    CHECK(a.has_value());
    if (a)
        CHECK_EQ(*a, std::string("Q0APA"));
    const auto b = RepeaterCallsignFromVendor(" Q0APB ");
    CHECK(b.has_value());
    if (b)
        CHECK_EQ(*b, std::string("Q0APB"));
    const auto c = RepeaterCallsignFromVendor("Q0ABC");
    CHECK(c.has_value());
    if (c)
    {
        CHECK_EQ(*c, std::string("Q0ABC"));
        CHECK(ValidUrfd(*c));
    }
    // a 2-letter prefix: 6 characters
    const auto d = RepeaterCallsignFromVendor("QQ0ABC");
    CHECK(d.has_value());
    if (d)
    {
        CHECK_EQ(*d, std::string("QQ0ABC"));
        CHECK(ValidUrfd(*d));
    }
    // urfd cuts N0CALL to N0CAL: 4 letters after the last digit are no callsign of its own
    for (const char *wrong : {"N0CALL", "N0ABCD", "123ABC", "Q0APAXXX", "RPT", "", "Q0 APA", "Q0-APA"})
        CHECK(!RepeaterCallsignFromVendor(wrong).has_value());
}

TEST(repeater_callsign_configured)
{
    std::map<uint32_t, std::string> byId;
    std::string error;
    CHECK(AddRepeaterCallsign(byId, "123456", " n0cal ", error));
    CHECK(AddRepeaterCallsign(byId, "4294967295", "Q0APA", error));
    CHECK(byId.size() == 2 && byId.at(123456) == "N0CAL" && byId.at(4294967295u) == "Q0APA");
    // no callsign: four letters behind the digit, too long, no digit, digits first, other characters
    for (const char *v : {"", "N0CALL", "N0CALABC", "NOCAL", "123AB", "N0-CA", "N0CAL A", "Q0"})
    {
        CHECK(!AddRepeaterCallsign(byId, "123457", v, error));
        CHECK(error.find("Callsign123457: ") == 0 && error.find("is no callsign") != std::string::npos);
    }
    for (const char *id : {"", "0", "x", "-1", "4294967296", "123457,123457"})
    {
        CHECK(!AddRepeaterCallsign(byId, id, "N0CAL", error));
        CHECK(error.find("Callsign<id>") != std::string::npos);
    }
    CHECK(!AddRepeaterCallsign(byId, "0123456", "Q0APB", error));
    CHECK(error.find("repeater 123456 has a callsign already") != std::string::npos);
    CHECK(byId.size() == 2 && byId.at(123456) == "N0CAL");
}
