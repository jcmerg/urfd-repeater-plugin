// IPSC authentication: HMAC-SHA1 over the packet, the first 10 bytes of the digest appended
//
// Port of RYSEN ipsc_master.py _check_auth / _auth_suffix and config.py _parse_ipsc_auth_key
// (RYSEN 4af599c, GPLv3), Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "core/Dmrd.h"
#include "core/Ns.h"

RPT_NS_BEGIN

class CIpscAuth
{
public:
    // hex text without spaces, first 40 characters, zero filled on the left; false if it is no hex
    static bool ParseKey(const std::string &hex, std::array<uint8_t, 20> &key);

    // key == nullptr: authentication off
    explicit CIpscAuth(const std::array<uint8_t, 20> *key);

    bool Enabled() const { return m_On; }

    // n > 10 and the last 10 bytes are the digest of the bytes before them
    bool Check(const uint8_t *p, size_t n) const;
    // packet + digest, the packet unchanged when off
    Bytes Sign(const Bytes &packet) const;

private:
    void Digest(const uint8_t *p, size_t n, uint8_t out[10]) const;

    bool m_On;
    std::array<uint8_t, 20> m_Key;
};

RPT_NS_END
