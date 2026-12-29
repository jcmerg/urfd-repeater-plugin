// Hytera IP Multi-Site data (SMS, private and to a group) <-> DMRD
//
// Port of the data half of RYSEN hytera_voice.py HyteraVoiceTranslator (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>

#include "core/DataBurst.h"
#include "core/Dmrd.h"
#include "core/Ns.h"

RPT_NS_BEGIN

// deviation from hytera_voice.py: one per repeater session next to its CHyteraVoice. RYSEN keeps stream, call and
// wire sequence of a slot for both, so that a burst of data in a call ends the call's stream
class CHyteraData
{
public:
    CHyteraData();

    // one 72-byte media packet with a data slot type: its burst, nothing for a repeated one or anything else
    std::optional<SDmrd> Translate(const uint8_t *p, size_t n, uint32_t peerId, Clock now);

    // a data burst of urfd -> the 72-byte media packet on the repeater's colour code
    Bytes Encode(const SDmrd &d, uint8_t cc, uint8_t quality = 0);

private:
    struct SIn
    {
        uint32_t stream = 0, src = 0, dst = 0;
        bool unit = true;
        uint8_t seq = 0;
        uint8_t lastType = 0;
        Clock last = 0;
    };
    struct SOut
    {
        uint32_t stream = 0, seq = 0;
    };
    std::array<SIn, 3> m_In{};       // by ts 1 and 2
    std::array<SOut, 3> m_Out{};
    uint8_t m_Seq = 0;
    std::mt19937 m_Rng;
};

RPT_NS_END
