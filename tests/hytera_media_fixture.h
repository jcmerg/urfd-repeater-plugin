// Media fixtures of the Hytera tests: the RD985 captures of RYSEN and its dmrd() helper
//
// Ports of RYSEN tests/test_hytera_inbound.py (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "core/Dmrd.h"
#include "hytera/HyteraConst.h"
#include "tests/hex.h"

// captures from RYSEN tests/test_hytera_inbound.py TS1_FIXTURES and TS2_HEADER (4af599c), the
// radio IDs replaced by made-up ones (see tests/vectors/hytera/README)
inline const char *const TS1_HEADER =
    "5a5a5a5a1c0000004100050101000000111111111111000040bc4b02ec08f802"
    "a029b07ee1fa6d4457ff5dd7def554325014a011e082415982a800dfec080100"
    "eb00000087d61200";
inline const char *const TS1_C =
    "5a5a5a5a1f000000410005010100000011117777111100004052a9cd1080a780"
    "6c49adc6c4c8e732fd55f77d765f8ccf5b3cc8bd32c4cfe63d8c005b10800100"
    "eb00000087d61200";
inline const char *const TS1_D =
    "5a5a5a5a20000000410005010100000011118888111100004024c8bf54e4cbe6"
    "3f88cf5981a9e176a030f000140969c0c05eadeb30876ac0566d000c54e40100"
    "eb00000087d61200";
inline const char *const TS1_E =
    "5a5a5a5a21000000410005010100000011119999111100004066adeb30876ac05"
    "66dfb0c87adc130c07000c040676d680c668ff9348448c4753d000e30870100"
    "eb00000087d61200";
inline const char *const TS1_F =
    "5a5a5a5a2200000041000501010000001111aaaa1111000040668ef934844ac4"
    "473df91d86afe1162171b1e146d73d5b0843afd936a47bc6433d002e34840100"
    "eb00000087d61200";
inline const char *const TS1_HYTERA_SYNC =
    "5a5a5a5a0000000042000501010000001111eeee111111114054000000000000"
    "00000000eb001200d6008700d45513103456131094561310ffffef082b8f0100"
    "eb00000087d61200";
inline const char *const TS1_A =
    "5a5a5a5a2300000041000501010000001111bbbb111100004001e8b952817361"
    "2a00b96b81e86152f05041c171e000736b2ae8b9528173612a00006b52810100"
    "eb00000087d61200";
inline const char *const TS1_B =
    "5a5a5a5a2400000041000501010000001111cccc111100004013e8b952817361"
    "2a00b96b81e86152a21d429121ce00736b2ae8b9528173612a00006b52810100"
    "eb00000087d61200";
inline const char *const TS1_TERM =
    "5a5a5a5a250000004300050101000000111122221111000040bc240238084802"
    "d829c07e41faad4457ff5dd7d9f540676817c016a08e415182b100ec38080100"
    "eb00000087d61200";
inline const char *const TS2_HEADER =
    "5a5a5a5a160000004100050102000000222211111111000040bc890e8a085402"
    "f03c201e61f36dc457ff5dd7def5e0320817c016a10a804d02b400ac8a080100"
    "2e09000087d61200";

inline const std::array<uint8_t, 33> &Payload()
{
    static const std::array<uint8_t, 33> p = [] {
        std::array<uint8_t, 33> a{};
        for (size_t i = 0; i < a.size(); i++)
            a[i] = uint8_t(i);
        return a;
    }();
    return p;
}

// RYSEN's dmrd() helper with the test IDs
inline RPT_NS::SDmrd Dmrd(uint8_t flags, uint32_t stream = 0x10203040, uint32_t src = 1234567, uint32_t dst = 9001,
                          uint8_t seq = 1, uint32_t rptr = 123456)
{
    RPT_NS::Bytes raw = FromHex("444d5244");
    raw.push_back(seq);
    for (int s = 16; s >= 0; s -= 8) raw.push_back(uint8_t(src >> s));
    for (int s = 16; s >= 0; s -= 8) raw.push_back(uint8_t(dst >> s));
    for (int s = 24; s >= 0; s -= 8) raw.push_back(uint8_t(rptr >> s));
    raw.push_back(flags);
    for (int s = 24; s >= 0; s -= 8) raw.push_back(uint8_t(stream >> s));
    raw.insert(raw.end(), Payload().begin(), Payload().end());
    raw.push_back(0);
    raw.push_back(0);
    RPT_NS::SDmrd d;
    RPT_NS::ParseDmrd(raw.data(), raw.size(), d);
    return d;
}

// a capture with another wire sequence (byte 4)
inline RPT_NS::Bytes WithSeq(const char *hex, uint8_t seq)
{
    RPT_NS::Bytes b = FromHex(hex);
    b[RPT_NS::MEDIA_SEQUENCE_OFFSET] = seq;
    return b;
}
