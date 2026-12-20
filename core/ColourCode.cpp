// The DMR colour code of a 33-byte burst: slot type (Golay(20,8)) and EMB (QR(16,7))
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#include "core/ColourCode.h"

#include <array>
#include <bitset>
#include <cstdint>
#include <optional>
#include <string>

#include "core/RepeaterConfig.h"

RPT_NS_BEGIN

namespace
{
constexpr uint32_t GOLAY_GENERATOR = 0xC75;   // x^11+x^10+x^6+x^5+x^4+x^2+1
constexpr uint32_t QR_GENERATOR = 0x139;      // x^8+x^5+x^4+x^3+1

constexpr int SLOT_TYPE_FIRST = 98;    // 10 bits, then the sync or the EMB and the embedded signalling
constexpr int SLOT_TYPE_SECOND = 156;  // 10 bits
constexpr int EMB_FIRST = 108;         // 8 bits
constexpr int EMB_SECOND = 148;        // 8 bits

// the remainder of v (bit length up to top+1) divided by the generator of degree deg
uint32_t Remainder(uint32_t v, uint32_t generator, int deg, int top)
{
    for (int i = top; i >= deg; i--)
        if (v >> i & 1)
            v ^= generator << (i - deg);
    return v;
}

unsigned Ones(uint32_t v) { return unsigned(std::bitset<32>(v).count()); }

int GetBit(const uint8_t *p, int i) { return (p[i >> 3] >> (7 - (i & 7))) & 1; }
void SetBit(uint8_t *p, int i, int v)
{
    const uint8_t m = uint8_t(0x80 >> (i & 7));
    if (v)
        p[i >> 3] |= m;
    else
        p[i >> 3] &= uint8_t(~m);
}

// n bits of the burst from bit "at", MSB first, into the low bits of the result
uint32_t GetBits(const uint8_t *p, int at, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++)
        v = v << 1 | uint32_t(GetBit(p, at + i));
    return v;
}

void PutBits(uint8_t *p, int at, int n, uint32_t v)
{
    for (int i = 0; i < n; i++)
        SetBit(p, at + i, int(v >> (n - 1 - i) & 1));
}
}   // namespace

uint32_t Golay2087Encode(uint8_t data)
{
    // the Golay(23,12) codeword of the data, its 11 parity bits and the overall parity bit of the 23
    const uint32_t parity11 = Remainder(uint32_t(data) << 11, GOLAY_GENERATOR, 11, 18);
    const uint32_t cw23 = uint32_t(data) << 11 | parity11;
    return uint32_t(data) << 12 | parity11 << 1 | (Ones(cw23) & 1);
}

SFecDecoded Golay2087Decode(uint32_t codeword20)
{
    SFecDecoded best;
    best.errors = 99;
    for (unsigned d = 0; d < 256; d++)
    {
        const unsigned e = Ones((Golay2087Encode(uint8_t(d)) ^ codeword20) & 0xFFFFF);
        if (e < best.errors)
        {
            best.data = uint8_t(d);
            best.errors = e;
        }
    }
    return best;
}

uint16_t Qr1676Encode(uint8_t data7)
{
    const uint32_t d = data7 & 0x7F;
    const uint32_t cw15 = d << 8 | Remainder(d << 8, QR_GENERATOR, 8, 14);
    return uint16_t(cw15 << 1 | (Ones(cw15) & 1));
}

SFecDecoded Qr1676Decode(uint16_t codeword16)
{
    SFecDecoded best;
    best.errors = 99;
    for (unsigned d = 0; d < 128; d++)
    {
        const unsigned e = Ones(uint32_t(Qr1676Encode(uint8_t(d)) ^ codeword16));
        if (e < best.errors)
        {
            best.data = uint8_t(d);
            best.errors = e;
        }
    }
    return best;
}

std::array<uint8_t, 2> EmbBytes(uint8_t cc, bool pi, uint8_t lcss)
{
    const uint16_t cw = Qr1676Encode(uint8_t((cc & 0x0F) << 3 | (pi ? 4 : 0) | (lcss & 3)));
    return {uint8_t(cw >> 8), uint8_t(cw)};
}

uint32_t BurstSlotType(const uint8_t *burst33)
{
    return GetBits(burst33, SLOT_TYPE_FIRST, 10) << 10 | GetBits(burst33, SLOT_TYPE_SECOND, 10);
}

uint16_t BurstEmb(const uint8_t *burst33)
{
    return uint16_t(GetBits(burst33, EMB_FIRST, 8) << 8 | GetBits(burst33, EMB_SECOND, 8));
}

void SetBurstSlotType(uint8_t *burst33, uint8_t cc, uint8_t dataType)
{
    const uint32_t cw = Golay2087Encode(uint8_t((cc & 0x0F) << 4 | (dataType & 0x0F)));
    PutBits(burst33, SLOT_TYPE_FIRST, 10, cw >> 10);
    PutBits(burst33, SLOT_TYPE_SECOND, 10, cw & 0x3FF);
}

void SetBurstEmb(uint8_t *burst33, uint8_t cc, bool pi, uint8_t lcss)
{
    const auto e = EmbBytes(cc, pi, lcss);
    PutBits(burst33, EMB_FIRST, 8, e[0]);
    PutBits(burst33, EMB_SECOND, 8, e[1]);
}

std::optional<uint8_t> SlotTypeColourCode(const uint8_t *burst33, uint8_t dataType)
{
    const auto r = Golay2087Decode(BurstSlotType(burst33));
    if (r.errors != 0 || (r.data & 0x0F) != (dataType & 0x0F))
        return std::nullopt;
    return uint8_t(r.data >> 4);
}

std::optional<uint8_t> EmbColourCode(const uint8_t *burst33)
{
    const auto r = Qr1676Decode(BurstEmb(burst33));
    if (r.errors != 0)
        return std::nullopt;
    return uint8_t(r.data >> 3);
}

void RecolourVoiceBurst(uint8_t *burst33, uint8_t cc, uint8_t fallbackLcss)
{
    const auto r = Qr1676Decode(BurstEmb(burst33));
    if (r.errors > QR1676_CORRECTS)
        SetBurstEmb(burst33, cc, false, fallbackLcss);
    else
        SetBurstEmb(burst33, cc, (r.data & 4) != 0, r.data & 3);
}

bool ParseColourCodeDigits(const std::string &digits, uint8_t &cc)
{
    if (digits.empty() || digits.size() > 2)
        return false;
    unsigned v = 0;
    for (char c : digits)
    {
        if (c < '0' || c > '9')
            return false;
        v = v * 10 + unsigned(c - '0');
    }
    if (v > 15)
        return false;
    cc = uint8_t(v);
    return true;
}

bool ParseColourCode(const std::string &value, uint8_t &cc)
{
    return ParseColourCodeDigits(Trim(value), cc);
}

const char *ColourSourceText(EColourSource s)
{
    switch (s)
    {
    case EColourSource::LEARNED:    return "learned";
    case EColourSource::CONFIGURED: return "configured";
    default:                        return "default";
    }
}

void SColourCodeState::ApplyColourSource(std::optional<uint8_t> configured, uint8_t deflt)
{
    if (configured)
    {
        colourCode = *configured;
        colourSource = EColourSource::CONFIGURED;
    }
    else if (learnedColourCode)
    {
        colourCode = *learnedColourCode;
        colourSource = EColourSource::LEARNED;
    }
    else
    {
        colourCode = deflt;
        colourSource = EColourSource::DEFAULT;
    }
}

std::string SColourCodeState::LearnFromField(uint8_t cc, std::optional<uint8_t> configured, uint8_t deflt,
                                             const std::string &who, bool trusted)
{
    if (learnedColourCode == cc)
    {
        pendingColourCode.reset();   // the learned value again: a stray field before it does not count
        return std::string();
    }
    // the first value from a trusted field at once, from an untrusted one on two consecutive fields; a change
    // needs the new value in two consecutive clean fields
    if ((learnedColourCode || !trusted) && pendingColourCode != cc)
    {
        pendingColourCode = cc;
        return std::string();
    }
    pendingColourCode.reset();
    const uint8_t previous = colourCode;
    learnedColourCode = cc;
    ApplyColourSource(configured, deflt);
    const std::string n = std::to_string(unsigned(cc));
    if (colourSource == EColourSource::CONFIGURED)
    {
        if (cc != colourCode && mismatchLogged != cc)
        {
            mismatchLogged = cc;
            return who + " transmits on colour code " + n + ", configured " + std::to_string(unsigned(colourCode)) +
                   " kept";
        }
        return std::string();
    }
    if (cc != previous)
        return who + " is on colour code " + n + " (learned)";
    return std::string();
}

void SColourCodeState::ForgetLearnedColourCode()
{
    learnedColourCode.reset();
    pendingColourCode.reset();
    mismatchLogged.reset();
}

RPT_NS_END
