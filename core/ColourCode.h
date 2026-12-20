// The DMR colour code of a 33-byte burst: the slot type of a data burst (Golay(20,8)) and the EMB of a voice
// burst (QR(16,7)), read and rewritten
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later
//
// The codes as ETSI TS 102 361-1 B.3.1 and B.3.2 define them: Golay(20,8) is the extended Golay(24,12) code
// (generator x^11+x^10+x^6+x^5+x^4+x^2+1, then an overall parity bit) shortened by 4 bits; QR(16,7) is the cyclic
// (15,7) code with generator x^8+x^5+x^4+x^3+1 and an overall parity bit. Decoded by the nearest codeword.
#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "core/Ns.h"

RPT_NS_BEGIN

struct SFecDecoded
{
    uint8_t data = 0;     // of the nearest codeword
    unsigned errors = 0;  // bits that differ from it; 0: the word is a codeword. Beyond GOLAY2087_CORRECTS or
                          // QR1676_CORRECTS the word is uncorrectable and data is a guess
};
constexpr unsigned GOLAY2087_CORRECTS = 3;
constexpr unsigned QR1676_CORRECTS = 2;

// the 20-bit codeword of a slot type (colour code in the top 4 data bits, data type in the low 4)
uint32_t Golay2087Encode(uint8_t data);
SFecDecoded Golay2087Decode(uint32_t codeword20);   // corrects up to 3 bit errors

// the 16-bit codeword of an EMB (7 data bits: colour code, PI, LCSS)
uint16_t Qr1676Encode(uint8_t data7);
SFecDecoded Qr1676Decode(uint16_t codeword16);      // corrects up to 2 bit errors

// the EMB as the two bytes around the embedded signalling of a voice burst (bits 108..115 and 148..155)
std::array<uint8_t, 2> EmbBytes(uint8_t cc, bool pi, uint8_t lcss);

// the fields of a 33-byte burst: the slot type at bits 98..107 and 156..165, the EMB at 108..115 and 148..155
uint32_t BurstSlotType(const uint8_t *burst33);
uint16_t BurstEmb(const uint8_t *burst33);
void SetBurstSlotType(uint8_t *burst33, uint8_t cc, uint8_t dataType);
void SetBurstEmb(uint8_t *burst33, uint8_t cc, bool pi, uint8_t lcss);

// the colour code of a field that is a codeword without a bit error (and, for the slot type, of that data type)
std::optional<uint8_t> SlotTypeColourCode(const uint8_t *burst33, uint8_t dataType);
std::optional<uint8_t> EmbColourCode(const uint8_t *burst33);

// a voice burst B..F on another colour code: the EMB again, PI and LCSS of its nearest codeword kept; an EMB beyond
// correction gets PI 0 and fallbackLcss. Nothing else of the burst (AMBE, embedded signalling) changes
void RecolourVoiceBurst(uint8_t *burst33, uint8_t cc, uint8_t fallbackLcss);

RPT_NS_END
