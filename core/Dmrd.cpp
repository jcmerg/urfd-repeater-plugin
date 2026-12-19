// DMRD frame: parse and build. Layout as in RYSEN _dispatch_ipsc_dmrd (RYSEN 4af599c).
// Copyright (C) 2026 Shane Daley, M0VUB; GPLv3 or later.
#include "core/Dmrd.h"

#include <cstring>
#include <string>

RPT_NS_BEGIN

static uint32_t Get24(const uint8_t *p) { return (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2]; }
static uint32_t Get32(const uint8_t *p) { return (uint32_t(p[0]) << 24) | Get24(p + 1); }
static void Put24(uint8_t *p, uint32_t v) { p[0] = uint8_t(v >> 16); p[1] = uint8_t(v >> 8); p[2] = uint8_t(v); }
static void Put32(uint8_t *p, uint32_t v) { p[0] = uint8_t(v >> 24); Put24(p + 1, v); }

std::string Ipv4Text(uint32_t ip)
{
    return std::to_string(ip >> 24) + "." + std::to_string(ip >> 16 & 255) + "." + std::to_string(ip >> 8 & 255) + "." +
           std::to_string(ip & 255);
}

std::string AddrText(const SAddr &a)
{
    return Ipv4Text(a.ip) + ":" + std::to_string(a.port);
}

bool ParseDmrd(const uint8_t *p, size_t n, SDmrd &out)
{
    if (n < DMRD_MIN_LEN || std::memcmp(p, "DMRD", 4) != 0)
        return false;
    out.seq = p[4];
    out.src = Get24(p + 5);
    out.dst = Get24(p + 8);
    out.rptr = Get32(p + 11);
    const uint8_t bits = p[15];
    out.slot = (bits & 0x80) ? 2 : 1;
    out.unit = (bits & 0x40) != 0;
    out.frameType = (bits >> 4) & 0x03;
    out.dtypeVseq = bits & 0x0F;
    out.streamId = Get32(p + 16);
    std::memcpy(out.payload.data(), p + 20, 33);
    out.ber = n >= 54 ? p[53] : 0;
    out.rssi = n >= 55 ? p[54] : 0;
    return true;
}

Bytes BuildDmrd(const SDmrd &d)
{
    Bytes b(DMRD_LEN, 0);
    std::memcpy(b.data(), "DMRD", 4);
    b[4] = d.seq;
    Put24(&b[5], d.src);
    Put24(&b[8], d.dst);
    Put32(&b[11], d.rptr);
    b[15] = uint8_t((d.slot == 2 ? 0x80 : 0) | (d.unit ? 0x40 : 0) | ((d.frameType & 0x03) << 4) | (d.dtypeVseq & 0x0F));
    Put32(&b[16], d.streamId);
    std::memcpy(&b[20], d.payload.data(), 33);
    b[53] = d.ber;
    b[54] = d.rssi;
    return b;
}

RPT_NS_END
