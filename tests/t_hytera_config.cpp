// [Hytera] Identity lines and the port range
#include "tests/check.h"

#include <cstdint>
#include <map>
#include <string>

#include "hytera/HyteraConfig.h"

using namespace RPT_NS;

TEST(hytera_identity_parse)
{
    SHyteraIdentity id;
    uint32_t ip = 0;
    std::string bad;

    CHECK(ParseIdentity("192.0.2.1", id, ip, bad));
    CHECK_EQ(ip, 0xC0000201u);
    CHECK(id.rdac);
    CHECK(!id.hmtp);

    CHECK(ParseIdentity("192.0.2.1,HMTP", id, ip, bad));
    CHECK(id.hmtp);
    CHECK(!id.rdac);

    CHECK(ParseIdentity("192.0.2.1, nordac", id, ip, bad));
    CHECK(!id.rdac);
    CHECK(!id.hmtp);

    CHECK(ParseIdentity(" 192.0.2.1 , hmtp , NoRdac ", id, ip, bad));
    CHECK(id.hmtp);
    CHECK(!id.rdac);

    CHECK(!ParseIdentity("192.0.2.1,FOO", id, ip, bad));
    CHECK_EQ(bad, std::string("FOO"));
    CHECK(!ParseIdentity("300.1.1.1", id, ip, bad));
    CHECK_EQ(bad, std::string("300.1.1.1"));
    CHECK(!ParseIdentity("", id, ip, bad));
    CHECK(!ParseIdentity("192.0.2.1,", id, ip, bad));
}

TEST(hytera_identity_lines)
{
    std::map<uint32_t, SHyteraIdentity> byIp;
    std::string error;

    CHECK(AddIdentity(byIp, "123456", "192.0.2.1", error));
    CHECK(AddIdentity(byIp, "123457", "192.0.2.2,HMTP", error));
    CHECK_EQ(byIp.size(), size_t(2));
    CHECK_EQ(byIp.at(0xC0000201u).id, uint32_t(123456));
    CHECK(byIp.at(0xC0000202u).hmtp);

    // the same ID twice, also with a leading zero
    CHECK(!AddIdentity(byIp, "0123456", "192.0.2.3", error));
    CHECK(error.find("123456") != std::string::npos);
    CHECK(!AddIdentity(byIp, "123457", "192.0.2.4", error));
    // the same IP twice
    CHECK(!AddIdentity(byIp, "123458", "192.0.2.1", error));
    CHECK(error.find("192.0.2.1") != std::string::npos);
    // no ID, an ID beyond 24 bits, a bad value
    CHECK(!AddIdentity(byIp, "", "192.0.2.5", error));
    CHECK(!AddIdentity(byIp, "0", "192.0.2.5", error));
    CHECK(!AddIdentity(byIp, "abc", "192.0.2.5", error));
    CHECK(!AddIdentity(byIp, "16777216", "192.0.2.5", error));
    CHECK(!AddIdentity(byIp, "123458", "192.0.2.5,FOO", error));
    CHECK(error.find("FOO") != std::string::npos);
    CHECK_EQ(byIp.size(), size_t(2));
    CHECK(AddIdentity(byIp, "16777215", "192.0.2.5,nordac", error));
}

TEST(hytera_identity_text_roundtrip)
{
    std::map<uint32_t, SHyteraIdentity> byIp, back;
    std::string error;
    CHECK(AddIdentity(byIp, "123456", "192.0.2.1", error));
    CHECK(AddIdentity(byIp, "123457", "192.0.2.2,HMTP", error));
    CHECK(AddIdentity(byIp, "123458", "192.0.2.3,NORDAC", error));
    const std::string text = IdentitiesText(byIp);
    CHECK(ParseIdentitiesText(text, back));
    CHECK_EQ(back.size(), size_t(3));
    for (const auto &kv : byIp)
    {
        CHECK(back.count(kv.first));
        CHECK_EQ(back[kv.first].id, kv.second.id);
        CHECK_EQ(back[kv.first].hmtp, kv.second.hmtp);
        CHECK_EQ(back[kv.first].rdac, kv.second.rdac);
    }
    CHECK(ParseIdentitiesText("", back));
    CHECK(back.empty());
    CHECK(!ParseIdentitiesText("123456=300.1.1.1", back));
}

TEST(hytera_port_range)
{
    CHECK(HyteraPortsFit(50000, 16));
    CHECK(HyteraPortsFit(65533, 1));    // service ports 65534 and 65535
    CHECK(!HyteraPortsFit(65534, 1));
    CHECK(!HyteraPortsFit(65530, 16));
    CHECK(HyteraPortsFit(1024, 256));
}

TEST(hytera_identity_colour_code_option)
{
    SHyteraIdentity id;
    uint32_t ip = 0;
    std::string bad;

    CHECK(ParseIdentity("192.0.2.10", id, ip, bad));
    CHECK(!id.colourCode.has_value());
    CHECK(ParseIdentity("192.0.2.10,CC3", id, ip, bad));
    CHECK_EQ(ip, 0xC000020Au);
    CHECK_EQ(id.colourCode.value_or(99), 3);
    CHECK(id.rdac);
    CHECK(!id.hmtp);
    CHECK(ParseIdentity("192.0.2.10, cc0", id, ip, bad));
    CHECK_EQ(id.colourCode.value_or(99), 0);
    CHECK(ParseIdentity("192.0.2.10,HMTP,CC15", id, ip, bad));
    CHECK_EQ(id.colourCode.value_or(99), 15);
    CHECK(id.hmtp);
    CHECK(ParseIdentity("192.0.2.10,CC7,NORDAC", id, ip, bad));
    CHECK_EQ(id.colourCode.value_or(99), 7);
    CHECK(!id.rdac);

    // 0 to 15 only, digits only, once
    for (const char *v : {"192.0.2.10,CC16", "192.0.2.10,CC", "192.0.2.10,CCx", "192.0.2.10,CC-1", "192.0.2.10,CC+3",
                          "192.0.2.10,CC 3", "192.0.2.10,CC100", "192.0.2.10,CC3,CC4", "192.0.2.10,C3"})
    {
        CHECK(!ParseIdentity(v, id, ip, bad));
        CHECK(!bad.empty());
    }
    CHECK(!ParseIdentity("192.0.2.10,CC16", id, ip, bad));
    CHECK_EQ(bad, std::string("CC16"));

    std::map<uint32_t, SHyteraIdentity> byIp;
    std::string error;
    CHECK(AddIdentity(byIp, "123456", "192.0.2.10,CC3", error));
    CHECK_EQ(byIp.at(0xC000020Au).colourCode.value_or(99), 3);
    CHECK(!AddIdentity(byIp, "123457", "192.0.2.11,CC16", error));
    CHECK(error.find("CC16") != std::string::npos);
    CHECK(error.find("CC<0-15>") != std::string::npos);
}

TEST(hytera_identity_colour_code_text_roundtrip)
{
    std::map<uint32_t, SHyteraIdentity> byIp, back;
    std::string error;
    CHECK(AddIdentity(byIp, "123456", "192.0.2.1,CC3", error));
    CHECK(AddIdentity(byIp, "123457", "192.0.2.2,HMTP,CC0", error));
    CHECK(AddIdentity(byIp, "123458", "192.0.2.3,NORDAC", error));
    const std::string text = IdentitiesText(byIp);
    CHECK(text.find("CC3") != std::string::npos);
    CHECK(ParseIdentitiesText(text, back));
    CHECK_EQ(back.size(), size_t(3));
    for (const auto &kv : byIp)
    {
        CHECK(back.count(kv.first));
        CHECK(back[kv.first].colourCode == kv.second.colourCode);
        CHECK_EQ(back[kv.first].hmtp, kv.second.hmtp);
        CHECK_EQ(back[kv.first].rdac, kv.second.rdac);
    }
}

TEST(hytera_colour_code_key)
{
    uint8_t cc = 99;
    CHECK(ParseColourCode("0", cc));
    CHECK_EQ(cc, 0);
    CHECK(ParseColourCode(" 15 ", cc));
    CHECK_EQ(cc, 15);
    CHECK(ParseColourCode("3", cc));
    CHECK_EQ(cc, 3);
    for (const char *v : {"16", "", "x", "-1", "+3", "1 5", "100", "3a"})
        CHECK(!ParseColourCode(v, cc));
    CHECK_EQ(cc, 3);
}
