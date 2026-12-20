// RDAC fixtures of the Hytera tests: the capture packets and the identification exchange of a RD985
//
// Ports of RYSEN tests/test_hytera_inbound.py (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#pragma once

#include <string>
#include <vector>

#include "core/Dmrd.h"
#include "hytera/HyteraConst.h"
#include "tests/hex.h"

// Capture of the GB7NR/IPSC2 link, as in RYSEN test_rdac_rssi_poll_matches_ipsc2_and_stamps_the_busy_slot
// (test_hytera_inbound.py:939-1015), unchanged. Repeater ID 235287 (0x039717), slot 2 at -71 dBm, later -84 dBm.
inline const char *RDAC_CAPTURE_RSSI_REQUEST = "7e040000201000060019d91b02d40206006400000001807103";
inline const char *RDAC_CAPTURE_HRNP_ACK_6   = "7e04001020100006000c61c9";
inline const char *RDAC_CAPTURE_RSSI_REPLY   = "7e040000102000060022b92f02d4820f0000179703000180000048c300008ec24003";
inline const char *RDAC_CAPTURE_RSSI_LATER   = "7e040000102000180022b91d02d4820f0000179703000180000048c30000a8c22603";
inline const char *RDAC_CAPTURE_CALL_START   = "7e040000102000050019d12402d6020600179703000201a003";
inline const char *RDAC_CAPTURE_REPEATER_ACK = "7e04001010200005000c71ba";

// the HRNP data packet with the RDAC response prefix and the repeater ID at 18 (24 bit, little endian)
inline RPT_NS::Bytes RdacIdPacket(uint32_t id)
{
    RPT_NS::Bytes p(24, 0);
    p[0] = 0x7e; p[1] = 0x04;
    p[RPT_NS::RDAC_REPEATER_ID_OFFSET] = uint8_t(id);
    p[RPT_NS::RDAC_REPEATER_ID_OFFSET + 1] = uint8_t(id >> 8);
    p[RPT_NS::RDAC_REPEATER_ID_OFFSET + 2] = uint8_t(id >> 16);
    return p;
}

inline void RdacPutUtf16(RPT_NS::Bytes &p, size_t begin, size_t end, const std::string &ascii)
{
    size_t o = begin;
    for (char c : ascii)
    {
        if (o + 2 > end)
            break;
        p[o++] = uint8_t(c);
        p[o++] = 0;
    }
    // the rest of the field stays NUL
}

// built as RYSEN test_rdac_metadata_is_published_after_full_exchange does (216 bytes, fields as in the RD985 capture)
inline RPT_NS::Bytes RdacIdentityPacket(uint32_t id, const std::string &callsign)
{
    RPT_NS::Bytes p(216, 0);
    p[0] = 0x7e; p[1] = 0x04;
    p[18] = uint8_t(id); p[19] = uint8_t(id >> 8); p[20] = uint8_t(id >> 16);
    RdacPutUtf16(p, 56, 88, "A9.00.00.000");
    RdacPutUtf16(p, 88, 108, callsign);
    RdacPutUtf16(p, 120, 184, "RD985-00000000-000000-U1-0-A");
    RdacPutUtf16(p, 184, 216, "0000000001");
    return p;
}

inline RPT_NS::Bytes RdacChannelPacket()
{
    RPT_NS::Bytes p(44, 0);
    p[0] = 0x7e; p[1] = 0x04;
    p[26] = 3;
    const uint32_t tx = 439500000, rx = 430500000;
    for (int i = 0; i < 4; i++)
    {
        p[29 + i] = uint8_t(tx >> (8 * i));
        p[33 + i] = uint8_t(rx >> (8 * i));
    }
    return p;
}

// the 13 responses of RYSEN test_rdac_metadata_is_published_after_full_exchange, in its order
inline std::vector<RPT_NS::Bytes> RdacExchangeResponses(uint32_t id, const std::string &callsign)
{
    const RPT_NS::Bytes keepalive = {0x00};
    const RPT_NS::Bytes step0Response(RPT_NS::RDAC_STEP0_RESPONSE.begin(), RPT_NS::RDAC_STEP0_RESPONSE.end());
    const RPT_NS::Bytes ack(RPT_NS::RDAC_STEP1_RESPONSE.begin(), RPT_NS::RDAC_STEP1_RESPONSE.end());
    const RPT_NS::Bytes data(RPT_NS::RDAC_ID_RESPONSE_PREFIX.begin(), RPT_NS::RDAC_ID_RESPONSE_PREFIX.end());
    const RPT_NS::Bytes close(RPT_NS::RDAC_STEP12_RESPONSE.begin(), RPT_NS::RDAC_STEP12_RESPONSE.end());
    const RPT_NS::Bytes identity = RdacIdentityPacket(id, callsign);
    const RPT_NS::Bytes channel = RdacChannelPacket();
    return {keepalive, step0Response, ack, identity, data, ack, identity, ack, ack, channel, ack, channel, close};
}
