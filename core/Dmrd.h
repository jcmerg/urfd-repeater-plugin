// DMRD frame (HomeBrew/MMDVM style), the internal frame format of the repeater plugin, and the SAddr
// address type with its helpers
//
// Layout as in RYSEN ipsc_master.py _dispatch_ipsc_dmrd (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/Ns.h"

RPT_NS_BEGIN

using Bytes = std::vector<uint8_t>;
using Clock = double;   // seconds

struct SAddr
{
    uint32_t ip = 0;
    uint16_t port = 0;
    bool operator==(const SAddr &o) const { return ip == o.ip && port == o.port; }
};

// "a.b.c.d" of an address in host order, "a.b.c.d:port" for log lines
std::string Ipv4Text(uint32_t ip);
std::string AddrText(const SAddr &a);

struct SDmrd
{
    uint8_t seq = 0;
    uint32_t src = 0, dst = 0, rptr = 0;
    uint8_t slot = 1;           // 1 or 2
    bool unit = false;          // private (unit to unit) call
    uint8_t frameType = 0;      // 0 voice, 1 voice sync, 2 data sync
    uint8_t dtypeVseq = 0;
    uint32_t streamId = 0;
    std::array<uint8_t, 33> payload{};
    uint8_t ber = 0, rssi = 0;
};

constexpr double OUTBOUND_GAP_TIMEOUT_S = 1.6;   // urfd's STREAM_TIMEOUT: no burst for this long ends an outbound call with a synthesized TERM

constexpr size_t DMRD_MIN_LEN = 53;
constexpr size_t DMRD_LEN = 55;

// "DMRD", n >= 53; BER and RSSI are taken from bytes 53/54 when present
bool ParseDmrd(const uint8_t *p, size_t n, SDmrd &out);
// 55 bytes, with BER and RSSI
Bytes BuildDmrd(const SDmrd &d);

RPT_NS_END
