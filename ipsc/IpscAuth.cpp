// IPSC authentication. Port of RYSEN ipsc_master.py _check_auth / _auth_suffix and config.py
// _parse_ipsc_auth_key (RYSEN 4af599c). Copyright (C) 2026 Shane Daley, M0VUB; GPLv3 or later.
#include "ipsc/IpscAuth.h"

#include <cstring>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include "ipsc/IpscConst.h"

RPT_NS_BEGIN

static int HexVal(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool CIpscAuth::ParseKey(const std::string &hex, std::array<uint8_t, 20> &key)
{
    std::string raw;
    for (char c : hex)
    {
        if (c != ' ')
        {
            raw += c;
        }
    }
    // _parse_ipsc_auth_key strips the ends first, so whitespace other than blanks is cut there only
    while (!raw.empty() && (raw.back() == '\t' || raw.back() == '\n' || raw.back() == '\r'))
    {
        raw.pop_back();
    }
    size_t b = 0;
    while (b < raw.size() && (raw[b] == '\t' || raw[b] == '\n' || raw[b] == '\r'))
    {
        b++;
    }
    raw.erase(0, b);
    if (raw.size() > 40)
    {
        raw.resize(40);
    }
    raw.insert(0, 40 - raw.size(), '0');   // zfill(40)
    std::array<uint8_t, 20> k;
    for (size_t i = 0; i < 20; i++)
    {
        int h = HexVal(raw[2 * i]), l = HexVal(raw[2 * i + 1]);
        if (h < 0 || l < 0)
        {
            return false;
        }
        k[i] = uint8_t(h << 4 | l);
    }
    key = k;
    return true;
}

CIpscAuth::CIpscAuth(const std::array<uint8_t, 20> *key) : m_On(key != nullptr), m_Key{}
{
    if (key)
    {
        m_Key = *key;
    }
}

void CIpscAuth::Digest(const uint8_t *p, size_t n, uint8_t out[10]) const
{
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    HMAC(EVP_sha1(), m_Key.data(), int(m_Key.size()), p, n, md, &len);
    std::memcpy(out, md, AUTH_DIGEST_LEN);
}

bool CIpscAuth::Check(const uint8_t *p, size_t n) const
{
    if (n <= size_t(AUTH_DIGEST_LEN))
    {
        return false;
    }
    uint8_t expected[AUTH_DIGEST_LEN];
    Digest(p, n - AUTH_DIGEST_LEN, expected);
    // deviation from ipsc_master.py _check_auth: constant time compare, the Python == is not
    return CRYPTO_memcmp(expected, p + n - AUTH_DIGEST_LEN, AUTH_DIGEST_LEN) == 0;
}

Bytes CIpscAuth::Sign(const Bytes &packet) const
{
    Bytes out = packet;
    if (m_On)
    {
        uint8_t d[AUTH_DIGEST_LEN];
        Digest(packet.data(), packet.size(), d);
        out.insert(out.end(), d, d + AUTH_DIGEST_LEN);
    }
    return out;
}

RPT_NS_END
