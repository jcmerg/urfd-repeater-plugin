// IPSC peer metadata: mode, flags and protocol bytes of a registration packet and their display texts
//
// Port of RYSEN ipsc_peer_meta.py (RYSEN 4af599c, GPLv3), Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>;
// the packet layout there is per node-dmr-lib
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>

#include "core/Ns.h"

RPT_NS_BEGIN

struct SIpscPeerStatus
{
    uint8_t mode = 0;
    std::array<uint8_t, 4> flags{};
    std::array<uint8_t, 4> protocol{};
};

// mode, flags and protocol bytes after the 5 byte header (opcode + peer ID); false if there is no mode byte.
// Missing flags or protocol bytes are zero (parse_ipsc_peer_status)
bool ParseIpscPeerStatus(const uint8_t *p, size_t n, SIpscPeerStatus &out, size_t offset = 5);

// the mode byte as text, e.g. "Digital TS1:IPSC TS2:IPSC" (the DESCRIPTION before its cut to 19 characters)
std::string IpscPeerModeText(uint8_t mode);

// DESCRIPTION (19), SOFTWARE_ID (40), PACKAGE_ID (40), SLOTS (1), IPSC_FLAGS (4 bytes), IPSC_PROTOCOL (4 bytes),
// the texts padded with blanks or cut to their width (ipsc_peer_display_fields)
std::map<std::string, std::string> IpscPeerDisplayFields(const SIpscPeerStatus &s);

RPT_NS_END
