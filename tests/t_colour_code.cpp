// Golay(20,8) of the slot type, QR(16,7) of the EMB, and the colour code of a 33-byte DMR burst
#include "tests/check.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "core/Bptc.h"
#include "core/ColourCode.h"
#include "tests/hex.h"

using namespace RPT_NS;

namespace
{
// where the 72-byte media body of a capture line starts: plain, behind HMTP or behind the routed HMTP prefix
size_t BodyAt(const Bytes &line) { return line.size() == 86 ? 14 : line.size() == 76 ? 4 : 0; }

// the 33-byte DMR burst of a Hytera media line (pairs swapped back)
std::array<uint8_t, 33> BurstOfMedia(const Bytes &line)
{
    const size_t at = BodyAt(line);
    std::array<uint8_t, 33> b{};
    for (size_t i = 0; i < 33; i++)
        b[i] = line[at + 26 + (i ^ 1)];
    return b;
}

uint16_t SlotMarker(const Bytes &line)
{
    const size_t at = BodyAt(line);
    return uint16_t(line[at + 18] << 8 | line[at + 19]);
}

int Bit(const uint8_t *p, int i) { return (p[i / 8] >> (7 - i % 8)) & 1; }
}   // namespace

TEST(golay2087_known_vectors)
{
    // the slot types dmr_utils3 const.py names for colour code 1 (SLOT_TYPE VOICE_LC_HEAD and VOICE_LC_TERM)
    CHECK_EQ(Golay2087Encode(0x11), 0x11B8Cu);
    CHECK_EQ(Golay2087Encode(0x12), 0x12A59u);
    CHECK_EQ(Golay2087Encode(0x00), 0u);
    for (unsigned d = 0; d < 256; d++)
    {
        const uint32_t cw = Golay2087Encode(uint8_t(d));
        CHECK_EQ(cw >> 12, d);   // systematic: the data in the top 8 bits
        const auto r = Golay2087Decode(cw);
        CHECK_EQ(unsigned(r.data), d);
        CHECK_EQ(r.errors, 0u);
    }
}

TEST(golay2087_corrects_three_errors)
{
    for (unsigned d = 0; d < 256; d += 7)
    {
        const uint32_t cw = Golay2087Encode(uint8_t(d));
        const uint32_t bad = cw ^ (1u << 19) ^ (1u << 7) ^ (1u << 0);
        const auto r = Golay2087Decode(bad);
        CHECK_EQ(unsigned(r.data), d);
        CHECK_EQ(r.errors, 3u);
    }
}

TEST(qr1676_known_vectors)
{
    // the EMB of bursts B..F with colour code 1, PI 0 (dmr_utils3 const.py, ipsc/IpscVoice.cpp)
    CHECK_EQ(Qr1676Encode(0x09), 0x1391);
    CHECK_EQ(Qr1676Encode(0x0B), 0x1774);
    CHECK_EQ(Qr1676Encode(0x0A), 0x1507);
    CHECK_EQ(Qr1676Encode(0x08), 0x11E2);
    CHECK_EQ(Qr1676Encode(0x01), 0x0273);
    CHECK_EQ(Qr1676Encode(0x7F), 0xFE5B);
    for (unsigned d = 0; d < 128; d++)
    {
        const uint16_t cw = Qr1676Encode(uint8_t(d));
        CHECK_EQ(unsigned(cw >> 9), d);
        const auto r = Qr1676Decode(cw);
        CHECK_EQ(unsigned(r.data), d);
        CHECK_EQ(r.errors, 0u);
        // two bit errors are corrected
        const auto r2 = Qr1676Decode(uint16_t(cw ^ 0x8001));
        CHECK_EQ(unsigned(r2.data), d);
        CHECK_EQ(r2.errors, 2u);
    }
}

TEST(emb_bytes_of_colour_code)
{
    CHECK_EQ(EmbBytes(1, false, 1), (std::array<uint8_t, 2>{0x13, 0x91}));
    CHECK_EQ(EmbBytes(1, false, 3), (std::array<uint8_t, 2>{0x17, 0x74}));
    CHECK_EQ(EmbBytes(1, false, 2), (std::array<uint8_t, 2>{0x15, 0x07}));
    CHECK_EQ(EmbBytes(1, false, 0), (std::array<uint8_t, 2>{0x11, 0xE2}));
    const auto e = EmbBytes(3, false, 1);
    CHECK_EQ(e[0] >> 4, 3);
}

TEST(captured_bursts_carry_their_colour_code)
{
    // RYSEN tests/fixtures/hytera (4af599c): the RD985 capture is on colour code 1, the HR1065 capture on 5. Their
    // header and terminator slot types and the EMB of bursts B..F (8888..CCCC) decode cleanly to it
    struct SCase { const char *file; uint8_t cc; };
    for (const SCase c : {SCase{"tests/vectors/hytera/normal_ts1.hex", 1}, SCase{"tests/vectors/hytera/hr1065_hmtp.hex", 5}})
    {
        size_t heads = 0, terms = 0, embs = 0;
        for (const Bytes &line : ReadHexLines(c.file))
        {
            if (line.size() != 72 && line.size() != 76 && line.size() != 86)
                continue;
            const auto b = BurstOfMedia(line);
            const uint16_t slot = SlotMarker(line);
            if (slot == 0x1111 || slot == 0x2222)
            {
                const uint8_t dt = slot == 0x1111 ? 1 : 2;
                const auto cc = SlotTypeColourCode(b.data(), dt);
                CHECK(cc.has_value());
                CHECK_EQ(cc.value_or(99), c.cc);
                (slot == 0x1111 ? heads : terms)++;
                // the other data type does not fit
                CHECK(!SlotTypeColourCode(b.data(), dt == 1 ? 2 : 1));
            }
            else if (slot >= 0x8888 && slot <= 0xCCCC)
            {
                const auto cc = EmbColourCode(b.data());
                CHECK(cc.has_value());
                CHECK_EQ(cc.value_or(99), c.cc);
                embs++;
            }
            else if (slot == 0x7777)
                CHECK(!EmbColourCode(b.data()));   // burst A has the voice sync, no EMB
        }
        CHECK(heads >= 1);
        CHECK(terms >= 1);
        if (c.cc == 1)
            CHECK_EQ(embs, size_t(5));
        else
            CHECK(embs >= 1);
    }
}

TEST(damaged_field_is_not_clean)
{
    const std::array<uint8_t, 9> lc = {0x00, 0x00, 0x00, 0x00, 0x23, 0x29, 0x12, 0xD6, 0x87};
    auto b = BptcBuildBurst(lc, 1);
    CHECK_EQ(SlotTypeColourCode(b.data(), 1).value_or(99), 1);
    b[12] ^= 0x01;   // bit 103: a slot type bit
    CHECK(!SlotTypeColourCode(b.data(), 1));
}

TEST(recolour_data_burst_keeps_the_rest)
{
    const std::array<uint8_t, 9> lc = {0x00, 0x00, 0x00, 0x00, 0x23, 0x29, 0x12, 0xD6, 0x87};
    for (uint8_t dt = 1; dt <= 2; dt++)
    {
        const auto orig = BptcBuildBurst(lc, dt);
        for (uint8_t cc = 0; cc < 16; cc++)
        {
            auto b = orig;
            SetBurstSlotType(b.data(), cc, dt);
            CHECK_EQ(SlotTypeColourCode(b.data(), dt).value_or(99), cc);
            for (int i = 0; i < 264; i++)
                if (!((i >= 98 && i < 108) || (i >= 156 && i < 166)))
                    CHECK_EQ(Bit(b.data(), i), Bit(orig.data(), i));
            // as BptcBuildBurst builds it for that colour code
            CHECK_EQ(b, BptcBuildBurst(lc, dt, cc));
            std::array<uint8_t, 9> back{};
            CHECK(BptcDecodeLc(b.data(), back));
            CHECK_EQ(back, lc);
        }
    }
}

TEST(recolour_voice_burst_keeps_ambe_lc_pi_and_lcss)
{
    // burst B of the RD985 capture (8888), colour code 1, LCSS 1
    std::array<uint8_t, 33> orig{};
    for (const Bytes &line : ReadHexLines("tests/vectors/hytera/normal_ts1.hex"))
        if (line.size() == 72 && SlotMarker(line) == 0x8888)
            orig = BurstOfMedia(line);
    CHECK_EQ(EmbColourCode(orig.data()).value_or(99), 1);
    for (uint8_t cc = 0; cc < 16; cc++)
    {
        auto b = orig;
        RecolourVoiceBurst(b.data(), cc, 0);
        CHECK_EQ(EmbColourCode(b.data()).value_or(99), cc);
        const auto r = Qr1676Decode(BurstEmb(b.data()));
        CHECK_EQ(r.data & 7, Qr1676Decode(BurstEmb(orig.data())).data & 7);   // PI and LCSS
        // only the EMB bits (108..115, 148..155) change: the AMBE (0..107, 156..263) and the LC fragment stay
        for (int i = 0; i < 264; i++)
            if (!((i >= 108 && i < 116) || (i >= 148 && i < 156)))
                CHECK_EQ(Bit(b.data(), i), Bit(orig.data(), i));
    }
}

TEST(bptc_build_burst_colour_code_one_unchanged)
{
    // the default is the slot type dmr_utils3 const.py has for colour code 1, as before
    const std::array<uint8_t, 9> lc = {0x00, 0x00, 0x00, 0x00, 0x23, 0x29, 0x12, 0xD6, 0x87};
    const uint8_t head[20] = {0,0,0,1,0,0,0,1,1,0,1,1,1,0,0,0,1,1,0,0};   // SLOT_TYPE['VOICE_LC_HEAD']
    const uint8_t term[20] = {0,0,0,1,0,0,1,0,1,0,1,0,0,1,0,1,1,0,0,1};   // SLOT_TYPE['VOICE_LC_TERM']
    for (uint8_t dt = 1; dt <= 2; dt++)
    {
        const auto b = BptcBuildBurst(lc, dt);
        CHECK_EQ(b, BptcBuildBurst(lc, dt, 1));
        const uint8_t *st = dt == 1 ? head : term;
        for (int i = 0; i < 10; i++)
        {
            CHECK_EQ(Bit(b.data(), 98 + i), int(st[i]));
            CHECK_EQ(Bit(b.data(), 156 + i), int(st[10 + i]));
        }
    }
}

// ---- the learning rules and the colour code keys, shared by both plugins ----

TEST(colour_code_digits_and_key)
{
    uint8_t cc = 99;
    CHECK(ParseColourCodeDigits("0", cc));
    CHECK_EQ(cc, 0);
    CHECK(ParseColourCodeDigits("15", cc));
    CHECK_EQ(cc, 15);
    CHECK(ParseColourCodeDigits("07", cc));
    CHECK_EQ(cc, 7);
    for (const char *v : {"", " 3", "3 ", "16", "100", "x", "-1", "+3", "3a"})
        CHECK(!ParseColourCodeDigits(v, cc));
    CHECK_EQ(cc, 7);
    CHECK(ParseColourCode(" 12\t", cc));
    CHECK_EQ(cc, 12);
    for (const char *v : {"16", "", "x", "-1", "+3", "1 5", "100", "3a"})
        CHECK(!ParseColourCode(v, cc));
    CHECK_EQ(cc, 12);
}

TEST(colour_code_state_sources)
{
    SColourCodeState s;
    CHECK_EQ(s.colourCode, 1);
    CHECK(s.colourSource == EColourSource::DEFAULT);
    s.ApplyColourSource(std::nullopt, 4);
    CHECK_EQ(s.colourCode, 4);
    CHECK_EQ(std::string(ColourSourceText(s.colourSource)), std::string("default"));
    CHECK_EQ(s.LearnFromField(6, std::nullopt, 4, "repeater 123456"),
             std::string("repeater 123456 is on colour code 6 (learned)"));
    CHECK_EQ(s.colourCode, 6);
    CHECK_EQ(std::string(ColourSourceText(s.colourSource)), std::string("learned"));
    // configured over learned
    s.ApplyColourSource(uint8_t(9), 4);
    CHECK_EQ(s.colourCode, 9);
    CHECK_EQ(std::string(ColourSourceText(s.colourSource)), std::string("configured"));
    s.ApplyColourSource(std::nullopt, 4);
    CHECK_EQ(s.colourCode, 6);
    s.ForgetLearnedColourCode();
    CHECK(!s.learnedColourCode && !s.pendingColourCode && !s.mismatchLogged);
    s.ApplyColourSource(std::nullopt, 4);
    CHECK_EQ(s.colourCode, 4);
    CHECK(s.colourSource == EColourSource::DEFAULT);
}

TEST(colour_code_state_learning_rules)
{
    SColourCodeState s;
    // the first clean field teaches at once; the value in use already is not logged
    CHECK_EQ(s.LearnFromField(1, std::nullopt, 1, "r"), std::string());
    CHECK(s.learnedColourCode == uint8_t(1));
    CHECK(s.colourSource == EColourSource::LEARNED);
    // a change needs two consecutive clean fields
    CHECK_EQ(s.LearnFromField(3, std::nullopt, 1, "r"), std::string());
    CHECK_EQ(s.colourCode, 1);
    CHECK(s.pendingColourCode == uint8_t(3));
    CHECK_EQ(s.LearnFromField(1, std::nullopt, 1, "r"), std::string());   // the learned value resets the count
    CHECK(!s.pendingColourCode);
    CHECK_EQ(s.LearnFromField(3, std::nullopt, 1, "r"), std::string());
    CHECK_EQ(s.LearnFromField(4, std::nullopt, 1, "r"), std::string());   // a third value replaces the pending
    CHECK_EQ(s.colourCode, 1);
    CHECK_EQ(s.LearnFromField(4, std::nullopt, 1, "r"), std::string("r is on colour code 4 (learned)"));
    CHECK_EQ(s.colourCode, 4);
    CHECK(!s.pendingColourCode);
    // a configured value wins; the mismatch is logged once per learned value
    SColourCodeState c;
    c.ApplyColourSource(uint8_t(2), 1);
    CHECK_EQ(c.LearnFromField(5, uint8_t(2), 1, "r"), std::string("r transmits on colour code 5, configured 2 kept"));
    CHECK_EQ(c.colourCode, 2);
    CHECK(c.colourSource == EColourSource::CONFIGURED);
    CHECK_EQ(c.LearnFromField(5, uint8_t(2), 1, "r"), std::string());
    CHECK_EQ(c.LearnFromField(2, uint8_t(2), 1, "r"), std::string());   // pending only
    CHECK_EQ(c.LearnFromField(2, uint8_t(2), 1, "r"), std::string());   // learned 2 = configured: no line
    CHECK(c.learnedColourCode == uint8_t(2));
}

TEST(colour_code_state_untrusted_first_value)
{
    // a field without FEC (an IPSC EMB) never sets the first value alone
    SColourCodeState s;
    CHECK_EQ(s.LearnFromField(3, std::nullopt, 1, "r", false), std::string());
    CHECK(!s.learnedColourCode);
    CHECK(s.pendingColourCode == uint8_t(3));
    CHECK_EQ(s.colourCode, 1);
    CHECK(s.colourSource == EColourSource::DEFAULT);
    CHECK_EQ(s.LearnFromField(3, std::nullopt, 1, "r", false), std::string("r is on colour code 3 (learned)"));
    CHECK(s.learnedColourCode == uint8_t(3));
    CHECK(!s.pendingColourCode);

    // a stray untrusted value, then a trusted header: the header's value at once
    SColourCodeState t;
    CHECK_EQ(t.LearnFromField(0, std::nullopt, 1, "r", false), std::string());
    CHECK_EQ(t.LearnFromField(5, std::nullopt, 1, "r", true), std::string("r is on colour code 5 (learned)"));
    CHECK(t.learnedColourCode == uint8_t(5));
    CHECK(!t.pendingColourCode);

    // two different untrusted values: the second replaces the pending one, nothing learned
    SColourCodeState u;
    u.LearnFromField(2, std::nullopt, 1, "r", false);
    u.LearnFromField(4, std::nullopt, 1, "r", false);
    CHECK(!u.learnedColourCode);
    CHECK(u.pendingColourCode == uint8_t(4));
    CHECK_EQ(u.LearnFromField(4, std::nullopt, 1, "r", false), std::string("r is on colour code 4 (learned)"));
}
