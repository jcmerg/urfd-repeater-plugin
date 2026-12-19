// Hytera IP Multi-Site Connect protocol constants
//
// Port of RYSEN hytera_const.py (RYSEN 4af599c, GPLv3), Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "core/Ns.h"

RPT_NS_BEGIN

// public service defaults used by Hytera CPS
constexpr uint16_t DEFAULT_P2P_PORT  = 50000;
constexpr uint16_t DEFAULT_DMR_PORT  = 50001;
constexpr uint16_t DEFAULT_RDAC_PORT = 50002;
constexpr unsigned PORTS_PER_SLOT    = 3;

// P2P negotiation packet markers
constexpr std::array<uint8_t, 3> P2P_COMMAND = {'P', '2', 'P'};
constexpr uint8_t P2P_COMMAND_REPLY = 0x50;
constexpr std::array<uint8_t, 5> P2P_PING_MARKER = {0x0a, 0x00, 0x00, 0x00, 0x14};
constexpr std::array<uint8_t, 5> P2P_ACK_MARKER  = {0x0c, 0x00, 0x00, 0x00, 0x14};

constexpr uint8_t P2P_REGISTRATION = 0x10;
constexpr uint8_t P2P_DMR_STARTUP  = 0x11;
constexpr uint8_t P2P_RDAC_STARTUP = 0x12;

constexpr size_t P2P_MIN_COMMAND_LEN    = 21;
constexpr size_t P2P_COMMAND_TYPE_OFFSET = 20;

// the negotiated service redirect is encoded little endian
constexpr uint8_t P2P_REDIRECT_ID = 0x0B;
constexpr std::array<uint8_t, 2> P2P_REDIRECT_SUFFIX = {0xff, 0x01};

// HR106x repeaters carry the same 72-byte media body on the P2P socket. Most packets have a four-byte HMTP
// prefix. A routed variant observed on an HR1065 adds "P2P1", the destination IPv4 address and a big endian port.
constexpr std::array<uint8_t, 4> HMTP_PREFIX = {'H', 'M', 'T', 'P'};
constexpr std::array<uint8_t, 8> HMTP_ROUTED_PREFIX = {'H', 'M', 'T', 'P', 'P', '2', 'P', '1'};
constexpr size_t HMTP_HEADER_LEN        = 4;
constexpr size_t HMTP_ROUTED_HEADER_LEN = 14;

// DMR media packet layout observed on RD6xx/RD9xx IP Multi-Site links
constexpr size_t MEDIA_MIN_LEN            = 72;
constexpr size_t MEDIA_SOURCE_PORT_OFFSET = 0;
constexpr size_t MEDIA_SEQUENCE_OFFSET    = 4;
constexpr size_t MEDIA_PACKET_TYPE_OFFSET = 8;
constexpr size_t MEDIA_TIMESLOT_OFFSET    = 16;
constexpr size_t MEDIA_SLOT_TYPE_OFFSET   = 18;
constexpr size_t MEDIA_COLOR_CODE_OFFSET  = 20;
constexpr size_t MEDIA_FRAME_TYPE_OFFSET  = 22;
constexpr size_t MEDIA_PAYLOAD_OFFSET     = 26;
constexpr size_t MEDIA_PAYLOAD_LEN        = 34;
constexpr size_t MEDIA_CALL_TYPE_OFFSET   = 62;
constexpr size_t MEDIA_DESTINATION_OFFSET = 63;
constexpr size_t MEDIA_SOURCE_OFFSET      = 67;

constexpr std::array<uint8_t, 2> TIMESLOT_1 = {0x11, 0x11};
constexpr std::array<uint8_t, 2> TIMESLOT_2 = {0x22, 0x22};
constexpr uint8_t CALL_PRIVATE = 0x00;
constexpr uint8_t CALL_GROUP   = 0x01;

constexpr uint16_t SLOT_VOICE_LC_HEADER     = 0x1111;
constexpr uint16_t SLOT_VOICE_LC_TERMINATOR = 0x2222;
// Hytera's envelope markers do not begin at BBBB. Capture comparison against the successful IPSC2 downlink proves
// that the DMR A-F burst cycle begins at 7777. BBBB is DMR Voice E and carries Hytera's EEEE1111 envelope prefix.
constexpr uint16_t SLOT_VOICE_A   = 0x7777;
constexpr uint16_t SLOT_VOICE_B   = 0x8888;
constexpr uint16_t SLOT_VOICE_C   = 0x9999;
constexpr uint16_t SLOT_VOICE_D   = 0xAAAA;
constexpr uint16_t SLOT_VOICE_E   = 0xBBBB;
constexpr uint16_t SLOT_VOICE_F   = 0xCCCC;
constexpr uint16_t SLOT_WAKEUP      = 0xDDDD;
constexpr uint16_t SLOT_HYTERA_SYNC = 0xEEEE;
// private SMS captured on a repeater: 3333 preamble, 4444 header, 5555 1/2-rate data. PD685G H-SMS uses 6666 for
// 3/4-rate data blocks
constexpr uint16_t SLOT_DATA_CSBK      = 0x3333;
constexpr uint16_t SLOT_DATA_HEADER    = 0x4444;
constexpr uint16_t SLOT_DATA_BLOCK     = 0x5555;
constexpr uint16_t SLOT_DATA_BLOCK_34  = 0x6666;

// DMRD voice subtype of each Hytera slot marker (VOICE_SLOT_DTYPE)
constexpr std::optional<uint8_t> VoiceSlotDtype(uint16_t slot)
{
    switch (slot)
    {
    case SLOT_VOICE_A: return 0;
    case SLOT_VOICE_B: return 1;
    case SLOT_VOICE_C: return 2;
    case SLOT_VOICE_D: return 3;
    case SLOT_VOICE_E: return 4;
    case SLOT_VOICE_F: return 5;
    default:           return std::nullopt;
    }
}

// Homebrew DATA_SYNC dtypes used by the UNIT DATA / SMS path (DATA_SLOT_DTYPE). Captured MD380/RD985 5555 bursts
// carry ETSI 1/2-rate slot type 7, not 3/4.
constexpr std::optional<uint8_t> DataSlotDtype(uint16_t slot)
{
    switch (slot)
    {
    case SLOT_DATA_CSBK:     return 3;
    case SLOT_DATA_HEADER:   return 6;
    case SLOT_DATA_BLOCK:    return 7;
    case SLOT_DATA_BLOCK_34: return 8;
    default:                 return std::nullopt;
    }
}

// the first capture-validated RDAC identity response is emitted after the OK-DMR step-1 request. It exposes the
// repeater's 24-bit DMR ID at 18:21.
constexpr std::array<uint8_t, 4> RDAC_ID_RESPONSE_PREFIX = {0x7e, 0x04, 0x00, 0x00};
constexpr size_t RDAC_REPEATER_ID_OFFSET = 18;
constexpr std::array<uint8_t, 12> RDAC_STEP0_REQUEST = {0x7e, 0x04, 0x00, 0xfe, 0x20, 0x10, 0x00, 0x00, 0x00, 0x0c, 0x60, 0xe1};
constexpr std::array<uint8_t, 4> RDAC_STEP0_RESPONSE = {0x7e, 0x04, 0x00, 0xfd};
constexpr std::array<uint8_t, 24> RDAC_STEP1_REQUEST = {
    0x7e, 0x04, 0x00, 0x00, 0x20, 0x10, 0x00, 0x01, 0x00, 0x18, 0x9b, 0x60,
    0x02, 0x04, 0x00, 0x05, 0x00, 0x64, 0x00, 0x00, 0x00, 0x01, 0xc4, 0x03};
constexpr std::array<uint8_t, 4> RDAC_STEP1_RESPONSE = {0x7e, 0x04, 0x00, 0x10};
constexpr std::array<uint8_t, 12> RDAC_STEP3_REQUEST   = {0x7e, 0x04, 0x00, 0x10, 0x20, 0x10, 0x00, 0x01, 0x00, 0x0c, 0x61, 0xce};
constexpr std::array<uint8_t, 12> RDAC_STEP4_REQUEST_1 = {0x7e, 0x04, 0x00, 0x10, 0x20, 0x10, 0x00, 0x02, 0x00, 0x0c, 0x61, 0xcd};
constexpr std::array<uint8_t, 25> RDAC_STEP4_REQUEST_2 = {
    0x7e, 0x04, 0x00, 0x00, 0x20, 0x10, 0x00, 0x02, 0x00, 0x19, 0x58, 0xa0, 0x02,
    0xd4, 0x02, 0x06, 0x00, 0x64, 0x00, 0x00, 0x00, 0x02, 0x00, 0xf0, 0x03};
constexpr std::array<uint8_t, 12> RDAC_STEP6_REQUEST_1 = {0x7e, 0x04, 0x00, 0x10, 0x20, 0x10, 0x00, 0x03, 0x00, 0x0c, 0x61, 0xcc};
constexpr std::array<uint8_t, 25> RDAC_STEP6_REQUEST_2 = {
    0x7e, 0x04, 0x00, 0x00, 0x20, 0x10, 0x00, 0x03, 0x00, 0x19, 0x73, 0x84, 0x02,
    0xd6, 0x82, 0x06, 0x00, 0x00, 0x64, 0x00, 0x00, 0x00, 0x02, 0x6e, 0x03};
constexpr std::array<uint8_t, 25> RDAC_STEP7_REQUEST = {
    0x7e, 0x04, 0x00, 0x00, 0x20, 0x10, 0x00, 0x04, 0x00, 0x19, 0x57, 0x9f, 0x02,
    0xd4, 0x02, 0x06, 0x00, 0x64, 0x00, 0x00, 0x00, 0x02, 0x01, 0xef, 0x03};
constexpr std::array<uint8_t, 24> RDAC_STEP10_REQUEST = {
    0x7e, 0x04, 0x00, 0x00, 0x20, 0x10, 0x00, 0x15, 0x00, 0x18, 0x9c, 0x4b,
    0x02, 0x05, 0x00, 0x05, 0x00, 0x64, 0x00, 0x00, 0x00, 0x01, 0xc3, 0x03};
constexpr std::array<uint8_t, 12> RDAC_STEP12_REQUEST_1 = {0x7e, 0x04, 0x00, 0x10, 0x20, 0x10, 0x00, 0x15, 0x00, 0x0c, 0x61, 0xba};
constexpr std::array<uint8_t, 12> RDAC_STEP12_REQUEST_2 = {0x7e, 0x04, 0x00, 0xfb, 0x20, 0x10, 0x00, 0x16, 0x00, 0x0c, 0x60, 0xce};
constexpr std::array<uint8_t, 4> RDAC_STEP12_RESPONSE   = {0x7e, 0x04, 0x00, 0xfa};

// outbound voice delivery: no burst for this long, the call ends with a synthesized TERM. Same rule as IpscConst.h
// (urfd's STREAM_TIMEOUT).
constexpr double OUTBOUND_GAP_TIMEOUT_S = 1.6;
// deviation from RYSEN hytera_master.py: how long after a service negotiation the repeater's second registration
// still counts as the expected follow-up (RYSEN: a literal 10)
constexpr double IDENTITY_WAIT_S = 10.0;

RPT_NS_END
