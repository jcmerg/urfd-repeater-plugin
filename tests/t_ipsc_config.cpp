// The colour code keys of the [IPSC] section: ColourCode and ColourCode<id>
#include "tests/check.h"

#include <cstdint>
#include <map>
#include <string>

#include "ipsc/IpscConfig.h"

using namespace RPT_NS;

TEST(ipsc_colour_code_key)
{
    // [IPSC] ColourCode takes the shared rule of core/ColourCode
    uint8_t cc = 99;
    CHECK(ParseColourCode(" 7 ", cc));
    CHECK_EQ(cc, 7);
    CHECK(!ParseColourCode("16", cc));
}

TEST(ipsc_colour_code_override_lines)
{
    std::map<uint32_t, uint8_t> byId;
    std::string error;
    CHECK(AddColourCodeOverride(byId, "123456", "3", error));
    CHECK(AddColourCodeOverride(byId, "123457", " 0 ", error));
    CHECK(AddColourCodeOverride(byId, "4294967295", "15", error));
    CHECK_EQ(byId.size(), size_t(3));
    CHECK_EQ(byId.at(123456), 3);
    CHECK_EQ(byId.at(123457), 0);
    CHECK_EQ(byId.at(4294967295u), 15);

    // a bad value or ID is a configuration error with its text
    const std::map<uint32_t, uint8_t> before = byId;
    for (const char *v : {"16", "", "x", "-1", "+3", "CC3", "1 5", "100"})
    {
        error.clear();
        CHECK(!AddColourCodeOverride(byId, "123458", v, error));
        CHECK(error.find("ColourCode123458") == 0);
        CHECK(error.find("0 to 15") != std::string::npos);
    }
    for (const char *id : {"", "0", "x", "12345a", "4294967296", "1,2", " "})
    {
        error.clear();
        CHECK(!AddColourCodeOverride(byId, id, "3", error));
        CHECK(error.find("repeater's DMR ID") != std::string::npos);
    }
    // the same repeater twice (ColourCode123456 and ColourCode0123456 are the same)
    error.clear();
    CHECK(!AddColourCodeOverride(byId, "0123456", "4", error));
    CHECK(error.find("already") != std::string::npos);
    CHECK(byId == before);
}

TEST(ipsc_colour_code_override_text_round_trip)
{
    std::map<uint32_t, uint8_t> byId, back;
    std::string error;
    CHECK(AddColourCodeOverride(byId, "123456", "3", error));
    CHECK(AddColourCodeOverride(byId, "123458", "12", error));
    const std::string text = ColourCodesText(byId);
    CHECK_EQ(text, std::string("123456=3;123458=12"));
    CHECK(ParseColourCodesText(text, back));
    CHECK(back == byId);
    CHECK(ParseColourCodesText("", back));
    CHECK(back.empty());
    CHECK(!ParseColourCodesText("123456=16", back));
    CHECK(!ParseColourCodesText("123456", back));
}
