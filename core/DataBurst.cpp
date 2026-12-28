// DMR data bursts, see core/DataBurst.h
//
// The rate 3/4 trellis is ported from urfd-ng's reflector/DmrData.cpp (0830d17), Copyright (C) 2026, GPLv3 or later.
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#include "core/DataBurst.h"

#include <algorithm>

#include "core/Bptc.h"
#include "core/ColourCode.h"

RPT_NS_BEGIN

namespace
{
bool GetBit(const uint8_t *p, size_t i) { return p[i / 8] & (0x80 >> (i % 8)); }
void SetBit(uint8_t *p, size_t i, bool v)
{
    const uint8_t m = uint8_t(0x80 >> (i % 8));
    p[i / 8] = uint8_t(v ? p[i / 8] | m : p[i / 8] & ~m);
}

const uint8_t BS_DATA_SYNC[6] = {0xDF, 0xF5, 0x7D, 0x75, 0xDF, 0x5D};

// 48 tribits and a closing 0 to 49 points of two dibits each, interleaved.
// The point for the last tribit and this one
const uint8_t TRELLIS_POINT[8][8] = {
    {0, 8, 4, 12, 2, 10, 6, 14}, {4, 12, 2, 10, 6, 14, 0, 8}, {1, 9, 5, 13, 3, 11, 7, 15}, {5, 13, 3, 11, 7, 15, 1, 9},
    {3, 11, 7, 15, 1, 9, 5, 13}, {7, 15, 1, 9, 5, 13, 3, 11}, {2, 10, 6, 14, 0, 8, 4, 12}, {6, 14, 0, 8, 4, 12, 2, 10}};
// the four bits of a point
const uint8_t TRELLIS_BITS[16] = {0x2, 0xA, 0x7, 0xF, 0xE, 0x6, 0xB, 0x3, 0xD, 0x5, 0x8, 0x0, 0x1, 0x9, 0x4, 0xC};
constexpr size_t POINTS = 49;

// where bit i of the points is in the burst: they go out in four runs of every fourth one
size_t TrellisBit(size_t i)
{
    const size_t point = i / 4, run = point % 4;
    const size_t bit = 4 * (point / 4 + (run ? 13 + 12 * (run - 1) : 0)) + i % 4;
    return bit < 98 ? bit : bit + 68;
}

void EncodeTrellis(const uint8_t *octets18, uint8_t *burst)
{
    uint8_t last = 0;
    for (size_t t = 0; t < POINTS; t++)
    {
        uint8_t tribit = 0;
        for (size_t i = 0; i < 3 && t + 1 < POINTS; i++)
            tribit = uint8_t(tribit << 1 | GetBit(octets18, 3 * t + i));
        const uint8_t bits = TRELLIS_BITS[TRELLIS_POINT[last][tribit]];
        for (size_t i = 0; i < 4; i++)
            SetBit(burst, TrellisBit(4 * t + i), bits & (8 >> i));
        last = tribit;
    }
}

// the most likely path (Viterbi)
void DecodeTrellis(const uint8_t *burst, uint8_t *octets18)
{
    uint8_t from[POINTS][8];
    unsigned cost[8] = {0, 1000, 1000, 1000, 1000, 1000, 1000, 1000};
    for (size_t t = 0; t < POINTS; t++)
    {
        uint8_t received = 0;
        for (size_t i = 0; i < 4; i++)
            received = uint8_t(received << 1 | GetBit(burst, TrellisBit(4 * t + i)));
        unsigned next[8];
        for (uint8_t tribit = 0; tribit < 8; tribit++)
        {
            next[tribit] = ~0U;
            for (uint8_t last = 0; last < 8; last++)
            {
                unsigned c = cost[last];
                for (uint8_t wrong = TRELLIS_BITS[TRELLIS_POINT[last][tribit]] ^ received; wrong; wrong &= uint8_t(wrong - 1))
                    c++;
                if (c < next[tribit])
                {
                    next[tribit] = c;
                    from[t][tribit] = last;
                }
            }
        }
        std::copy(next, next + 8, cost);
    }
    uint8_t tribit = 0;   // the closing one
    for (size_t t = POINTS - 1; t > 0; t--)
    {
        tribit = from[t][tribit];
        for (size_t i = 0; i < 3; i++)
            SetBit(octets18, 3 * (t - 1) + i, tribit & (4 >> i));
    }
}
}   // namespace

std::array<uint8_t, 33> BuildDataBurst(const uint8_t *octets, uint8_t dataType, uint8_t cc)
{
    std::array<uint8_t, 33> burst{};
    if (dataType == DT_RATE_34)
        EncodeTrellis(octets, burst.data());
    else
        BptcPutOctets(burst.data(), octets);
    SetBurstSlotType(burst.data(), cc, dataType);
    for (size_t i = 0; i < 48; i++)
        SetBit(burst.data(), 108 + i, GetBit(BS_DATA_SYNC, i));
    return burst;
}

Bytes DataBurstOctets(const std::array<uint8_t, 33> &burst, uint8_t dataType)
{
    Bytes octets(DataOctets(dataType), 0);
    if (dataType == DT_RATE_34)
        DecodeTrellis(burst.data(), octets.data());
    else
        BptcGetOctets(burst.data(), octets.data());
    return octets;
}

bool CDataPacketEnd::Add(const Bytes &octets, uint8_t dataType)
{
    if (dataType == DT_DATA_HEADER)
    {
        const uint8_t format = octets[0] & 0x0F;
        if (format == 15)   // a second header
            m_ToFollow = std::max(m_ToFollow - 1, -1);
        else if (format == 13)
            m_ToFollow = (octets[0] & 0x30) | (octets[1] & 0x0F);
        else
            m_ToFollow = format >= 1 && format <= 3 ? octets[8] & 0x7F : -1;
        m_SecondHeader = (format == 2 || format == 3) && (octets[1] >> 4) == 9;
    }
    else if (dataType == DT_RATE_12 || dataType == DT_RATE_34)
    {
        // MMDVMHost does not pass on the second header of a packet off the air (ipsc2mmdvm, DataBurstEndsCall)
        m_ToFollow = std::max(m_ToFollow - (m_SecondHeader ? 2 : 1), -1);
        m_SecondHeader = false;
    }
    else
        return false;
    if (m_ToFollow != 0)
        return false;
    m_ToFollow = -1;
    return true;
}

RPT_NS_END
