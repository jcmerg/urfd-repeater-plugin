// [IPSC] and [Hytera] list and option parsing
#include "tests/check.h"

#include "core/RepeaterConfig.h"

using namespace RPT_NS;

TEST(config_id_list)
{
    std::set<uint32_t> ids;
    std::string bad;
    CHECK(ParseIdList("", ids, bad));
    CHECK(ids.empty());
    CHECK(ParseIdList(" 1234567, 123456 ,4294967295", ids, bad));
    CHECK_EQ(ids.size(), size_t(3));
    CHECK(ids.count(1234567) && ids.count(123456) && ids.count(4294967295u));
    CHECK(!ParseIdList("123456,abc", ids, bad));
    CHECK_EQ(bad, std::string("abc"));
    CHECK(!ParseIdList("0", ids, bad));
    CHECK(!ParseIdList("4294967296", ids, bad));
    CHECK(!ParseIdList("123456,", ids, bad));
    CHECK(!ParseIdList("-1", ids, bad));
}

TEST(config_ipv4_list)
{
    std::set<uint32_t> ips;
    std::string bad;
    CHECK(ParseIpv4List("", ips, bad));
    CHECK(ParseIpv4List("192.0.2.1, 198.51.100.7", ips, bad));
    CHECK_EQ(ips.size(), size_t(2));
    CHECK(ips.count(0xC0000201u) && ips.count(0xC6336407u));
    CHECK(ParseIpv4List("0.0.0.0", ips, bad));
    for (const char *wrong : {"192.0.2", "192.0.2.256", "192.0.2.1.5", "192.0.2.", "example.org", "01.2.3.4", "2001:db8::1"})
    {
        CHECK(!ParseIpv4List(wrong, ips, bad));
        CHECK_EQ(bad, std::string(wrong));
    }
}

TEST(config_repeater_statics)
{
    std::vector<uint32_t> tgs;
    std::string bad;
    CHECK(ParseRepeaterStatics("TS1=9001;TS2=9002,9003", tgs, bad));
    CHECK_EQ(tgs.size(), size_t(3));
    CHECK(tgs == std::vector<uint32_t>({9001, 9002, 9003}));
    CHECK(ParseRepeaterStatics(" ts2 = 9002 ;", tgs, bad));
    CHECK(tgs == std::vector<uint32_t>({9002}));
    CHECK(ParseRepeaterStatics("", tgs, bad));
    CHECK(tgs.empty());
    CHECK(!ParseRepeaterStatics("TS3=9001", tgs, bad));
    CHECK_EQ(bad, std::string("TS3=9001"));
    CHECK(!ParseRepeaterStatics("TS1=9001;TS2=x", tgs, bad));
    CHECK_EQ(bad, std::string("x"));
    CHECK(!ParseRepeaterStatics("TS1=", tgs, bad));
    CHECK(!ParseRepeaterStatics("9001", tgs, bad));
    CHECK(!ParseRepeaterStatics("TS1=123456789", tgs, bad));
}

TEST(config_text_helpers)
{
    CHECK_EQ(Trim(" \tQ0APA \t"), std::string("Q0APA"));
    CHECK_EQ(Trim("  "), std::string());
    CHECK_EQ(Upper("q0apb,ts1"), std::string("Q0APB,TS1"));
    CHECK(AllDigits("123456"));
    CHECK(AllDigits("12345678", 8));
    CHECK(!AllDigits("123456789", 8));
    CHECK(!AllDigits(""));
    CHECK(!AllDigits("12a"));
}
