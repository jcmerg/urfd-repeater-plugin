// AMBE 49 bit <-> 72 bit frame conversion and the layout of three AMBE frames in a DMR voice burst
//
// Port of dmr_utils3 ambe_utils.py (dmr_utils3 079d3e4, GPLv3),
// Copyright (c) 2017 Mike Zingman N4IRR, 2026 Cortney T. Buffington.
#pragma once

#include <array>
#include <cstdint>

#include "core/Ns.h"

RPT_NS_BEGIN

// one 49 bit frame (7 bytes, MSB first, bit 49 padding) <-> one 72 bit frame (9 bytes)
std::array<uint8_t, 9> Ambe49To72(const std::array<uint8_t, 7> &ambe49);    // convert49BitTo72BitAMBE
std::array<uint8_t, 7> Ambe72To49(const std::array<uint8_t, 9> &ambe72);    // convert72BitTo49BitAMBE

// the three AMBE frames of a 33 byte DMR voice burst and back; the middle 48 bits (sync or EMB) are kept
// frame 1 = bits 0..71, frame 2 = bits 72..107 and 156..191, frame 3 = bits 192..263
void ExtractAmbe72(const uint8_t *payload33, std::array<std::array<uint8_t, 9>, 3> &out);
void InsertAmbe72(uint8_t *payload33, const std::array<std::array<uint8_t, 9>, 3> &in);

// the 19 byte AMBE field of an IPSC voice packet: three 49 bit frames at bit offsets 0, 50, 100
void SplitIpscAmbe(const uint8_t *ambe19, std::array<std::array<uint8_t, 7>, 3> &out);
void JoinIpscAmbe(const std::array<std::array<uint8_t, 7>, 3> &in, uint8_t *ambe19);

RPT_NS_END
