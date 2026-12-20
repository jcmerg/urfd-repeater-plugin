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
#include <string>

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

// a colour code key of the configuration: exactly one or two decimal digits, 0 to 15 ("CC<n>" of a Hytera
// Identity); ParseColourCode allows blanks and tabs around them ([IPSC] and [Hytera] ColourCode, ColourCode<id>)
bool ParseColourCodeDigits(const std::string &digits, uint8_t &cc);
bool ParseColourCode(const std::string &value, uint8_t &cc);

// where the colour code of what goes to a repeater comes from: the section's ColourCode, learned from the repeater,
// configured for the repeater
enum class EColourSource { DEFAULT, LEARNED, CONFIGURED };
const char *ColourSourceText(EColourSource s);   // "default", "learned", "configured"

// the colour code of a repeater's session: what goes to it, and the one its clean fields carry. Learning rules:
// the first value from a trusted field at once, from an untrusted one on two consecutive fields; a change of a
// learned value needs the new value in two consecutive clean fields (a clean field with the learned value resets the count, a third value replaces the pending one);
// a configured value wins over a learned one. The caller passes clean fields only, never an all-zero one
struct SColourCodeState
{
    uint8_t colourCode = 1;
    EColourSource colourSource = EColourSource::DEFAULT;
    std::optional<uint8_t> learnedColourCode;
    std::optional<uint8_t> pendingColourCode;   // another value in the last clean field: a second one switches
    std::optional<uint8_t> mismatchLogged;      // the learned colour code last logged against a configured one

    // colourCode and colourSource: configured, else the learned value, else the default
    void ApplyColourSource(std::optional<uint8_t> configured, uint8_t deflt);
    // one clean field's colour code; trusted: a field whose check makes a wrong value unlikely enough to learn it
    // alone (an FEC-clean Hytera field, an IPSC header or terminator with an RS(12,9)-valid LC), untrusted: an
    // IPSC EMB byte, which has no FEC. Returns the line to log, empty for none: "<who> is on colour code N (learned)"
    // when the colour code in use changes, "<who> transmits on colour code N, configured C kept" once per learned
    // value that differs from a configured one
    std::string LearnFromField(uint8_t cc, std::optional<uint8_t> configured, uint8_t deflt, const std::string &who,
                               bool trusted = true);
    // the session starts again: nothing learned (ApplyColourSource follows)
    void ForgetLearnedColourCode();
};

RPT_NS_END
