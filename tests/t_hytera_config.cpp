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
