// BPTC(196,96) full LC of voice header/terminator bursts, RS(12,9), embedded LC
//
// Port of dmr_utils3 bptc.py, rs129.py, hamming.py, crc.py (dmr_utils3 079d3e4, GPLv3),
// Copyright (C) 2016-2018 Cortney T. Buffington, N0MJS and the K0USY Group
// Copyright (C) 2015 by Jonathan Naylor G4KLX
#pragma once

#include <array>
#include <cstdint>

#include "core/Ns.h"

RPT_NS_BEGIN

// RS(12,9) parity of a 9 byte LC, masked for dataType 1 (voice header, 0x96) or 2 (terminator, 0x99)
std::array<uint8_t, 3> Rs129Parity(const std::array<uint8_t, 9> &lc, uint8_t dataType);

// full LC (9 bytes) -> the 196 BPTC bits (25 bytes, MSB first, the last 4 bits are 0)
std::array<uint8_t, 25> BptcEncodeLc(const std::array<uint8_t, 9> &lc, uint8_t dataType);

// any 12 octets <-> the 196 BPTC bits, in a burst (bits 0..97 and 166..263): encode_19696, and its way back, which
// corrects what the Hamming rows and columns can. Whether the octets are right only their CRC tells
void BptcPutOctets(uint8_t *burst33, const uint8_t *octets12);
void BptcGetOctets(const uint8_t *burst33, uint8_t *octets12);
// the 33 byte burst of a voice header/terminator: BPTC info bits, slot type (colour code cc) and data sync
std::array<uint8_t, 33> BptcBuildBurst(const std::array<uint8_t, 9> &lc, uint8_t dataType, uint8_t cc = 1);

// the 9 byte LC of a voice header/terminator burst; false if the RS(12,9) check of either mask fails
bool BptcDecodeLc(const uint8_t *payload33, std::array<uint8_t, 9> &lc);

// the embedded LC of a voice superframe as the fragments of bursts B, C, D, E (32 bits each)
std::array<std::array<uint8_t, 4>, 4> EmbeddedLcFragments(const std::array<uint8_t, 9> &lc);

// the 9 byte LC out of the four fragments (decode_emblc); no error check, as in the original
std::array<uint8_t, 9> EmbeddedLcDecode(const std::array<std::array<uint8_t, 4>, 4> &frags);

RPT_NS_END
