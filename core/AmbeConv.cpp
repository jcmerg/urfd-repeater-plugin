// AMBE 49 bit <-> 72 bit conversion. Port of dmr_utils3 ambe_utils.py (dmr_utils3 079d3e4).
// Copyright (C) 2017 Mike Zingman N4IRR, 2026 Cortney T. Buffington; GPLv3 or later.
// The IPSC field helpers follow RYSEN ipsc_voice.py (RYSEN 4af599c), Copyright (C) 2026 Shane Daley, M0VUB.
#include "core/AmbeConv.h"

RPT_NS_BEGIN

namespace {

// DMR AMBE interleave schedule (rW, rX, rY, rZ)
const uint8_t rW[36] = { 0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,1, 0,1,0,1,0,2, 0,2,0,2,0,2, 0,2,0,2,0,2 };
const uint8_t rX[36] = { 23,10,22,9,21,8, 20,7,19,6,18,5, 17,4,16,3,15,2, 14,1,13,0,12,10, 11,9,10,8,9,7, 8,6,7,5,6,4 };
const uint8_t rY[36] = { 0,2,0,2,0,2, 0,2,0,3,0,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3, 1,3,1,3,1,3 };
const uint8_t rZ[36] = { 5,3,4,2,3,1, 2,0,1,13,0,12, 22,11,21,10,20,9, 19,8,18,7,17,6, 16,5,15,4,14,3, 13,2,12,1,11,0 };

typedef uint8_t Frame[4][24];   // C0..C3, bit per byte

inline int GetBit(const uint8_t *p, int i) { return (p[i >> 3] >> (7 - (i & 7))) & 1; }
inline void SetBit(uint8_t *p, int i, int v)
{
    const uint8_t m = uint8_t(0x80 >> (i & 7));
    if (v) p[i >> 3] |= m; else p[i >> 3] &= uint8_t(~m);
}

// golay2312: [23,12] Golay codeword, [checkbits(11), data(12)]
uint32_t Golay2312(uint32_t cw)
{
    const uint32_t POLY = 0xAE3;
    cw &= 0xFFF;
    const uint32_t c = cw;
    for (int i = 1; i <= 12; i++)
    {
        if (cw & 1)
            cw ^= POLY;
        cw >>= 1;
    }
    return (cw << 12) | c;
}

// parity: overall parity of the codeword, 0 if even
uint32_t Parity(uint32_t cw)
{
    uint32_t p = (cw & 0xFF) ^ ((cw >> 8) & 0xFF) ^ ((cw >> 16) & 0xFF);
    p ^= p >> 4;
    p ^= p >> 2;
    p ^= p >> 1;
    return p & 1;
}

// demodulateAmbe3600x2450: pseudo-random demodulation of C1
void Demodulate(Frame fr)
{
    uint32_t pr[24];
    uint32_t foo = 0;
    for (int i = 23; i > 11; i--)
        foo = (foo << 1) | fr[0][i];
    pr[0] = 16 * foo;
    for (int i = 1; i < 24; i++)
        pr[i] = (173 * pr[i - 1] + 13849) & 0xFFFF;
    for (int i = 1; i < 24; i++)
        pr[i] >>= 15;
    int k = 1;
    for (int j = 22; j >= 0; j--)
        fr[1][j] ^= uint8_t(pr[k++]);
}

// convert49BitAmbeTo72BitFrames: raw 49 bits plus ECC into C0..C3
void To4x24(const uint8_t *d, Frame fr)
{
    uint32_t tmp = 0;
    for (int i = 11; i >= 0; i--)
        tmp = (tmp << 1) | GetBit(d, i);
    tmp = Golay2312(tmp);
    tmp |= Parity(tmp) << 23;
    for (int i = 23; i >= 0; i--) { fr[0][i] = tmp & 1; tmp >>= 1; }

    tmp = 0;
    for (int i = 23; i > 11; i--)
        tmp = (tmp << 1) | GetBit(d, i);
    tmp = Golay2312(tmp);
    for (int j = 22; j >= 0; j--) { fr[1][j] = tmp & 1; tmp >>= 1; }
    fr[1][23] = 0;

    for (int j = 10; j >= 0; j--)
        fr[2][j] = uint8_t(GetBit(d, 34 - j));
    for (int j = 13; j >= 0; j--)
        fr[3][j] = uint8_t(GetBit(d, 48 - j));
}

// eccAmbe3600x2450Data: pick the 49 raw bits out of C0..C3
void From4x24(const Frame fr, uint8_t *d)
{
    int n = 0;
    for (int j = 23; j > 11; j--) SetBit(d, n++, fr[0][j]);
    for (int j = 22; j > 10; j--) SetBit(d, n++, fr[1][j]);
    for (int j = 10; j >= 0; j--) SetBit(d, n++, fr[2][j]);
    for (int j = 13; j >= 0; j--) SetBit(d, n++, fr[3][j]);
}

}   // namespace

// convert49BitTo72BitAMBE
std::array<uint8_t, 9> Ambe49To72(const std::array<uint8_t, 7> &ambe49)
{
    Frame fr = {};
    To4x24(ambe49.data(), fr);      // convert49BitAmbeTo72BitFrames
    Demodulate(fr);                 // demodulateAmbe3600x2450
    std::array<uint8_t, 9> out{};   // interleave
    int n = 0;
    for (int i = 0; i < 36; i++)
    {
        SetBit(out.data(), n++, fr[rW[i]][rX[i]]);
        SetBit(out.data(), n++, fr[rY[i]][rZ[i]]);
    }
    return out;
}

// convert72BitTo49BitAMBE
std::array<uint8_t, 7> Ambe72To49(const std::array<uint8_t, 9> &ambe72)
{
    Frame fr = {};
    int n = 0;
    for (int i = 0; i < 36; i++)    // deinterleave
    {
        fr[rW[i]][rX[i]] = uint8_t(GetBit(ambe72.data(), n++));
        fr[rY[i]][rZ[i]] = uint8_t(GetBit(ambe72.data(), n++));
    }
    Demodulate(fr);
    std::array<uint8_t, 7> out{};
    From4x24(fr, out.data());       // eccAmbe3600x2450Data
    return out;
}

void ExtractAmbe72(const uint8_t *p, std::array<std::array<uint8_t, 9>, 3> &out)
{
    for (auto &f : out) f.fill(0);
    for (int i = 0; i < 72; i++)
        SetBit(out[0].data(), i, GetBit(p, i));
    for (int i = 0; i < 36; i++)
    {
        SetBit(out[1].data(), i, GetBit(p, 72 + i));
        SetBit(out[1].data(), 36 + i, GetBit(p, 156 + i));
    }
    for (int i = 0; i < 72; i++)
        SetBit(out[2].data(), i, GetBit(p, 192 + i));
}

void InsertAmbe72(uint8_t *p, const std::array<std::array<uint8_t, 9>, 3> &in)
{
    for (int i = 0; i < 72; i++)
        SetBit(p, i, GetBit(in[0].data(), i));
    for (int i = 0; i < 36; i++)
    {
        SetBit(p, 72 + i, GetBit(in[1].data(), i));
        SetBit(p, 156 + i, GetBit(in[1].data(), 36 + i));
    }
    for (int i = 0; i < 72; i++)
        SetBit(p, 192 + i, GetBit(in[2].data(), i));
}

// RYSEN ipsc_voice.py _extract_ambe_from_dmrd / translate: bits [0:49], [50:99], [100:149]
void SplitIpscAmbe(const uint8_t *ambe19, std::array<std::array<uint8_t, 7>, 3> &out)
{
    for (int f = 0; f < 3; f++)
    {
        out[f].fill(0);
        for (int i = 0; i < 49; i++)
            SetBit(out[f].data(), i, GetBit(ambe19, f * 50 + i));
    }
}

void JoinIpscAmbe(const std::array<std::array<uint8_t, 7>, 3> &in, uint8_t *ambe19)
{
    for (int i = 0; i < 19; i++)
        ambe19[i] = 0;
    for (int f = 0; f < 3; f++)
        for (int i = 0; i < 49; i++)
            SetBit(ambe19, f * 50 + i, GetBit(in[f].data(), i));
}

RPT_NS_END
