// IPSC HMAC-SHA1 authentication and key parsing
#include "tests/check.h"
#include "ipsc/IpscAuth.h"
#include "ipsc/IpscConst.h"

using namespace RPT_NS;

static std::array<uint8_t, 20> Key1234()
{
    std::array<uint8_t, 20> k;
    CHECK(CIpscAuth::ParseKey("0000000000000000000000000000000000001234", k));
    return k;
}

TEST(auth_key_parse)
{
    std::array<uint8_t, 20> k, e{};
    e[18] = 0x1A; e[19] = 0x2B;
    CHECK(CIpscAuth::ParseKey("1A2B", k));
    CHECK(k == e);
    CHECK(CIpscAuth::ParseKey("1A 2B", k));
    CHECK(k == e);
    // 41 characters: the first 40 are used
    CHECK(CIpscAuth::ParseKey("0000000000000000000000000000000000001A2B9", k));
    CHECK(k == e);
    CHECK(!CIpscAuth::ParseKey("zz", k));
}

TEST(auth_roundtrip)
{
    auto key = Key1234();
    CIpscAuth a(&key);
    Bytes p = {0x90, 0x00, 0x01, 0xE2, 0x40, 0x6A, 1, 2, 3};
    Bytes s = a.Sign(p);
    CHECK_EQ(s.size(), p.size() + AUTH_DIGEST_LEN);
    CHECK(a.Check(s.data(), s.size()));
    for (size_t i = 0; i < s.size(); i++)
    {
        Bytes t = s;
        t[i] ^= 0x01;
        CHECK(!a.Check(t.data(), t.size()));
    }
}

TEST(auth_rejects_short_and_wrong)
{
    auto key = Key1234();
    CIpscAuth a(&key);
    Bytes ten(10, 0);
    CHECK(!a.Check(ten.data(), ten.size()));
    CHECK(!a.Check(ten.data(), 0));
    Bytes nodigest = {0x90, 0, 1, 0xE2, 0x40, 0x6A, 0, 0, 0, 5, 4, 2, 4, 1};
    CHECK(!a.Check(nodigest.data(), nodigest.size()));
}

TEST(auth_off)
{
    CIpscAuth a(nullptr);
    Bytes p = {1, 2, 3};
    CHECK(a.Sign(p) == p);
}

TEST(auth_matches_python)
{
    auto key = Key1234();
    CIpscAuth a(&key);
    Bytes p = {0x90, 0x00, 0x01, 0xE2, 0x40, 0x6A, 0x00, 0x00, 0x00, 0x05, 0x04, 0x02, 0x04, 0x01};
    Bytes s = a.Sign(p);
    Bytes digest(s.begin() + p.size(), s.end());
    Bytes expected = {0x30, 0x47, 0xe9, 0x21, 0xcf, 0x28, 0xa0, 0xf9, 0x57, 0xbe};
    CHECK_EQ(digest, expected);
}
