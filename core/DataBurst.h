// DMR data bursts: the octets of a control block, data header, rate 1/2 or rate 3/4 block, and the 33-byte burst
//
// BPTC(196,96) as core/Bptc, with the error correction of its Hamming rows and columns. The rate 3/4 trellis is a
// port of urfd-ng's reflector/DmrData.cpp (0830d17, GPLv3 or later), after ETSI TS 102 361-1 B.2.4
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/Dmrd.h"
#include "core/Ns.h"

RPT_NS_BEGIN

// data types of the slot type (ETSI TS 102 361-1, table 6.1), the ones a repeater carries as private data
constexpr uint8_t DT_CSBK        = 3;
constexpr uint8_t DT_DATA_HEADER = 6;
constexpr uint8_t DT_RATE_12     = 7;
constexpr uint8_t DT_RATE_34     = 8;

constexpr bool IsDataType(uint8_t dataType)
{
    return dataType == DT_CSBK || dataType == DT_DATA_HEADER || dataType == DT_RATE_12 || dataType == DT_RATE_34;
}
// a DMRD of private data: a data sync frame of one of these types
inline bool IsDataDmrd(const SDmrd &d) { return d.frameType == 2 && IsDataType(d.dtypeVseq); }

// octets of a burst: 18 for rate 3/4, else 12
constexpr size_t DataOctets(uint8_t dataType) { return dataType == DT_RATE_34 ? 18 : 12; }

// DataOctets(dataType) octets <-> the burst with slot type and base station data sync
std::array<uint8_t, 33> BuildDataBurst(const uint8_t *octets, uint8_t dataType, uint8_t cc);
Bytes DataBurstOctets(const std::array<uint8_t, 33> &burst, uint8_t dataType);

// where a packet of data ends: its header says how many blocks follow (ETSI TS 102 361-1, 8.2.1)
class CDataPacketEnd
{
public:
    // the next burst's octets; true: the last one of the packet, its last block or a header without any
    bool Add(const Bytes &octets, uint8_t dataType);

private:
    int m_ToFollow = -1;            // -1: no header, or one whose blocks are not known
    bool m_SecondHeader = false;    // announced by the header, counted in its blocks
};

RPT_NS_END
