#include "tests/check.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "core/AmbeConv.h"
#include "core/Dmrd.h"

using namespace RPT_NS;

namespace {

// IPSC packet lines of a vector file: "<ts> <burst type decimal> <hex>"
std::vector<std::pair<int, std::vector<uint8_t>>> ReadIpscVectors(const char *path)
{
    std::vector<std::pair<int, std::vector<uint8_t>>> v;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line))
    {
        std::istringstream is(line);
        int ts, type;
        std::string hex;
        if (!(is >> ts >> type >> hex))
            continue;
        std::vector<uint8_t> b;
        for (size_t i = 0; i + 1 < hex.size(); i += 2)
            b.push_back(uint8_t(std::stoi(hex.substr(i, 2), nullptr, 16)));
        v.push_back({type, b});
    }
    return v;
}

}   // namespace

TEST(ambe_roundtrip_vectors)
{
    const auto lines = ReadIpscVectors("tests/vectors/lateentry_ipsc_in.txt");
    CHECK(!lines.empty());
    int frames = 0;
    for (const auto &l : lines)
    {
        if (l.first != 0x0A && l.first != 0x8A)
            continue;
        if (l.second.size() < 52 || (l.second[30] != 0x0A && l.second[30] != 0x8A))
            continue;
        std::array<std::array<uint8_t, 7>, 3> f;
        SplitIpscAmbe(&l.second[33], f);
        for (const auto &x : f)
        {
            CHECK_EQ(Ambe72To49(Ambe49To72(x)), x);
            frames++;
        }
        uint8_t back[19];
        JoinIpscAmbe(f, back);
        // the bits 49, 99 and 149 between the frames are padding; the rest comes back as it was
        for (int i = 0; i < 152; i++)
        {
            if (i == 49 || i == 99 || i == 149)
                continue;
            const int a = (back[i / 8] >> (7 - i % 8)) & 1, b = (l.second[33 + i / 8] >> (7 - i % 8)) & 1;
            CHECK_EQ(a, b);
        }
    }
    CHECK(frames >= 3);
}

TEST(ambe_silence)
{
    // RYSEN _make_ambe_silence_ipsc: the 72 bit silence 49 bits, converted back
    const std::array<uint8_t, 9> s72 = { 0xAC, 0xAA, 0x40, 0x20, 0x00, 0x44, 0x40, 0x80, 0x80 };
    CHECK_EQ(Ambe49To72(Ambe72To49(s72)), s72);
}

TEST(ambe_burst_layout)
{
    uint8_t p[33];
    for (int i = 0; i < 33; i++)
        p[i] = uint8_t(i * 7 + 3);
    std::array<std::array<uint8_t, 9>, 3> a;
    ExtractAmbe72(p, a);
    // frame 1 is the first 9 bytes, frame 3 the last 9
    CHECK(std::equal(a[0].begin(), a[0].end(), p));
    CHECK(std::equal(a[2].begin(), a[2].end(), p + 24));
    uint8_t q[33];
    for (int i = 0; i < 33; i++)
        q[i] = uint8_t(~p[i]);
    InsertAmbe72(q, a);
    // the 48 bits in the middle (bits 108..155) stay, the rest is as in p
    for (int i = 0; i < 264; i++)
    {
        const bool mid = i >= 108 && i < 156;
        const int pb = (p[i / 8] >> (7 - i % 8)) & 1, qb = (q[i / 8] >> (7 - i % 8)) & 1;
        CHECK_EQ(qb, mid ? 1 - pb : pb);
    }
}

TEST(ambe_real_voice_bursts)
{
    // DMRD voice bursts of ipsc2hbp's private call vectors: 49 -> 72 gives back the received 72 bits
    std::ifstream f("tests/vectors/pvt_hbp_in.txt");
    std::string line;
    int frames = 0;
    while (std::getline(f, line))
    {
        Bytes b;
        for (size_t i = 0; i + 1 < line.size(); i += 2)
            b.push_back(uint8_t(std::stoi(line.substr(i, 2), nullptr, 16)));
        SDmrd d;
        if (!ParseDmrd(b.data(), b.size(), d) || d.frameType == 2)
            continue;
        std::array<std::array<uint8_t, 9>, 3> a;
        ExtractAmbe72(d.payload.data(), a);
        for (const auto &x : a)
        {
            CHECK_EQ(Ambe49To72(Ambe72To49(x)), x);
            frames++;
        }
    }
    CHECK(frames >= 3);
}
