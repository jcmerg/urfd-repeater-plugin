#include "tests/check.h"

#include <fstream>
#include <string>

#include "core/Bptc.h"
#include "core/Dmrd.h"

using namespace RPT_NS;

TEST(bptc_lc_roundtrip)
{
    // group call to 9001 from 1234567
    const std::array<uint8_t, 9> lc = { 0x00, 0x00, 0x00, 0x00, 0x23, 0x29, 0x12, 0xD6, 0x87 };
    for (uint8_t type = 1; type <= 2; type++)
    {
        const auto burst = BptcBuildBurst(lc, type);
        std::array<uint8_t, 9> back{};
        CHECK(BptcDecodeLc(burst.data(), back));
        CHECK_EQ(back, lc);
    }
}

TEST(bptc_rs129_vector)
{
    // the LC and masked header parity in a Motorola VOICE_HEAD of tests/vectors/lateentry_ipsc_in.txt;
    // (rs129.py's own self test names da 4d 5a for its LC, a typo: its bptc.py names da d4 5a, as computed here)
    const std::array<uint8_t, 9> lc = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x2f, 0x9b, 0xe5 };
    const std::array<uint8_t, 3> par = { 0x0b, 0xbe, 0xbf };
    CHECK_EQ(Rs129Parity(lc, 1), par);
    // the terminator mask differs by 0x96 ^ 0x99 = 0x0f in every byte
    const auto t = Rs129Parity(lc, 2);
    for (int i = 0; i < 3; i++)
        CHECK_EQ(t[i], uint8_t(par[i] ^ 0x0f));
}

TEST(bptc_decode_rejects_damage)
{
    const std::array<uint8_t, 9> lc = { 0x00, 0x00, 0x00, 0x00, 0x23, 0x29, 0x12, 0xD6, 0x87 };
    auto burst = BptcBuildBurst(lc, 1);
    burst[25] ^= 0x08;  // bit 204 = interleaved position of an LC bit
    std::array<uint8_t, 9> back{};
    CHECK(!BptcDecodeLc(burst.data(), back));
}

TEST(bptc_burst_has_slot_type_and_sync)
{
    const std::array<uint8_t, 9> lc = { 0x00, 0x00, 0x00, 0x00, 0x23, 0x29, 0x12, 0xD6, 0x87 };
    const auto b = BptcBuildBurst(lc, 1);
    // data sync 0xDFF57D75DF5D sits in bits 108..155, shifted by 4 bits in bytes 13..19
    CHECK_EQ(b[13] & 0x0F, 0x0D);
    CHECK_EQ(b[14], 0xFF);
    CHECK_EQ(b[19] & 0xF0, 0xD0);
}

TEST(emblc_roundtrip)
{
    const std::array<uint8_t, 9> lc = { 0x00, 0x00, 0x00, 0x00, 0x23, 0x29, 0x12, 0xD6, 0x87 };
    const auto f = EmbeddedLcFragments(lc);
    CHECK_EQ(EmbeddedLcDecode(f), lc);
    const std::array<uint8_t, 9> lc2 = { 0x00, 0x10, 0x20, 0x00, 0x0c, 0x30, 0x2f, 0x9b, 0xe5 };
    CHECK_EQ(EmbeddedLcDecode(EmbeddedLcFragments(lc2)), lc2);
}

TEST(bptc_decodes_real_headers)
{
    // DMRD data sync frames of voice headers and terminators in ipsc2hbp's parity vectors
    std::ifstream f("tests/vectors/parity_in_dmrd.txt");
    std::string line;
    int n = 0;
    while (std::getline(f, line))
    {
        Bytes b;
        for (size_t i = 0; i + 1 < line.size(); i += 2)
            b.push_back(uint8_t(std::stoi(line.substr(i, 2), nullptr, 16)));
        SDmrd d;
        if (!ParseDmrd(b.data(), b.size(), d) || d.frameType != 2 || (d.dtypeVseq != 1 && d.dtypeVseq != 2))
            continue;
        std::array<uint8_t, 9> lc{};
        CHECK(BptcDecodeLc(d.payload.data(), lc));
        // and our encoder gives the burst's 196 bits back
        const auto enc = BptcBuildBurst(lc, d.dtypeVseq);
        CHECK(std::equal(enc.begin(), enc.begin() + 12, d.payload.begin()));
        n++;
    }
    CHECK(n >= 1);
}
