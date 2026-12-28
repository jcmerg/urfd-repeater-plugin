// Motorola IPSC protocol constants
//
// Port of RYSEN ipsc_const.py (RYSEN 4af599c, GPLv3), derived there from DMRlink (1f50db2) and ipsc2hbp (b85edda),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "core/Dmrd.h"
#include "core/Ns.h"

RPT_NS_BEGIN

// IPSC opcodes
constexpr uint8_t GROUP_VOICE        = 0x80;
constexpr uint8_t PRIVATE_VOICE      = 0x81;
constexpr uint8_t GROUP_DATA         = 0x83;   // DMRlink ipsc_const.py
constexpr uint8_t PRIVATE_DATA       = 0x84;
constexpr uint8_t BURST_SYNC_LOST    = 0x13;   // burst type of the packet that ends a data call (dmrgo v2.0.8, ipsc)
constexpr uint8_t MASTER_REG_REQ     = 0x90;
constexpr uint8_t MASTER_REG_REPLY   = 0x91;
constexpr uint8_t PEER_LIST_REQ      = 0x92;
constexpr uint8_t PEER_LIST_REPLY    = 0x93;
constexpr uint8_t MASTER_ALIVE_REQ   = 0x96;
constexpr uint8_t MASTER_ALIVE_REPLY = 0x97;
constexpr uint8_t DE_REG_REQ         = 0x9A;
constexpr uint8_t DE_REG_REPLY       = 0x9B;
constexpr uint8_t XCMP_XNL           = 0x70;

// burst types inside GROUP_VOICE
constexpr uint8_t VOICE_HEAD  = 0x01;
constexpr uint8_t VOICE_TERM  = 0x02;
constexpr uint8_t SLOT1_VOICE = 0x0A;
constexpr uint8_t SLOT2_VOICE = 0x8A;

constexpr std::array<uint8_t, 4> IPSC_VER = {0x04, 0x02, 0x04, 0x01};

constexpr uint8_t TS_CALL_MSK = 0x20;
constexpr uint8_t END_MSK     = 0x40;
constexpr uint8_t PRIVACY_MSK = 0x80;   // the call is encrypted (dmrgo v2.0.8 v2/transport/ipsc/types.go, CallInfo)

constexpr size_t GV_PEER_ID_OFF    = 1;
constexpr size_t GV_CALL_SEQ_OFF   = 5;
constexpr size_t GV_SRC_SUB_OFF    = 6;
constexpr size_t GV_DST_GROUP_OFF  = 9;
constexpr size_t GV_CALL_INFO_OFF  = 17;
constexpr size_t GV_BURST_TYPE_OFF = 30;
constexpr size_t GV_PAYLOAD_OFF    = 31;
constexpr size_t GV_MIN_LEN        = 31;
constexpr size_t GV_HEAD_LEN       = 54;   // extended VOICE_HEAD / VOICE_TERM (Motorola / ipsc2hbp)
constexpr size_t GV_VOICE_LEN      = 52;   // extended SLOT_VOICE burst
// VOICE_HEAD / VOICE_TERM (Motorola layout, as ipsc2hbp captures them): the LC, its RS(12,9) parity, and the slot
// type the repeater decoded (colour code << 4 | data type 1 or 2), without its Golay parity
constexpr size_t GV_HEAD_LC_OFF    = 38;
constexpr size_t GV_HEAD_RS_OFF    = 47;
constexpr size_t GV_HEAD_SLOT_TYPE_OFF = 51;
// SLOT_VOICE: the byte after the burst type counts the bytes that follow it; in bursts B..F the last of them is the
// EMB the repeater decoded (colour code << 4 | PI << 3 | LCSS << 1), without its QR parity
constexpr size_t GV_VOICE_COUNT_OFF = 31;
constexpr uint8_t GV_VOICE_COUNT_BCDF = 0x19;   // B, C, D, F, and E without the LC repeat
constexpr uint8_t GV_VOICE_COUNT_E    = 0x22;   // E with the LC repeat

constexpr uint8_t DEFAULT_PEER_CALL_TYPE = 0x02;
constexpr uint8_t DEFAULT_PRIVATE_PEER_CALL_TYPE = 0x01;
constexpr std::array<uint8_t, 4> DEFAULT_PEER_CALL_CTRL = {0x00, 0x00, 0x43, 0xE2};

// DMRD byte 15, unit (private) call flag (as hblink / bridge_master)
constexpr uint8_t HBPF_UNIT_CALL = 0x40;

// outbound voice delivery (ipsc2hbp translate/const.py)
constexpr int JITTER_BUFFER_DEPTH = 2;       // slots x 60 ms before the first voice delivery
// deviation from RYSEN ipsc_const.py: MAX_SYNTH_BURSTS (6 silence slots, then a synthesized TERM) became a time,
// urfd's STREAM_TIMEOUT (ipsc2hbp translate/const.py has 25 slots, 1.5 s): a source whose delay jumps keeps its call (CIpscVoice::DeliverSlot);
// the time is OUTBOUND_GAP_TIMEOUT_S in core/Dmrd.h
constexpr double SLOT_INTERVAL_S = 0.060;    // TDMA cadence Motorola repeaters expect

constexpr int AUTH_DIGEST_LEN = 10;

// default capability bytes of an IPSC master (DMRlink safe defaults)
constexpr uint8_t DEFAULT_IPSC_MODE_BYTE = 0x6A;
constexpr std::array<uint8_t, 4> DEFAULT_IPSC_FLAGS_BYTES = {0x00, 0x00, 0x00, 0x05};   // VOICE + MSTR_PEER
constexpr uint8_t FLAG_DATA = 0x08;   // of the last one: data calls (DMRlink ipsc_mask.py DATA_CALL_MSK, dmrgo)

// DMRD flags (byte 15), as hblink / ipsc2hbp
constexpr uint8_t HBPF_TGID_TS2            = 0x80;
constexpr uint8_t HBPF_FRAMETYPE_VOICE     = 0x00;
constexpr uint8_t HBPF_FRAMETYPE_VOICESYNC = 0x10;
constexpr uint8_t HBPF_FRAMETYPE_DATASYNC  = 0x20;

// opcode_name()
inline std::string OpcodeName(uint8_t opcode)
{
    switch (opcode)
    {
    case GROUP_VOICE:        return "GROUP_VOICE";
    case PRIVATE_VOICE:      return "PRIVATE_VOICE";
    case MASTER_REG_REQ:     return "MASTER_REG_REQ";
    case MASTER_REG_REPLY:   return "MASTER_REG_REPLY";
    case PEER_LIST_REQ:      return "PEER_LIST_REQ";
    case PEER_LIST_REPLY:    return "PEER_LIST_REPLY";
    case MASTER_ALIVE_REQ:   return "MASTER_ALIVE_REQ";
    case MASTER_ALIVE_REPLY: return "MASTER_ALIVE_REPLY";
    case DE_REG_REQ:         return "DE_REG_REQ";
    case DE_REG_REPLY:       return "DE_REG_REPLY";
    default:
        {
            static const char *hex = "0123456789abcdef";
            return std::string("0x") + hex[opcode >> 4] + hex[opcode & 15];
        }
    }
}

RPT_NS_END
