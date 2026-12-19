// Hytera IP Multi-Site wire helpers. Port of RYSEN hytera_const.py (helpers) and hytera_master.py (build_*)
// (RYSEN 4af599c). Copyright (C) 2026 Shane Daley, M0VUB; GPLv3 or later.
#include "hytera/HyteraWire.h"

#include <algorithm>
#include <cstring>

#include "hytera/HyteraConst.h"

RPT_NS_BEGIN

namespace {

template <size_t N>
bool StartsWith(const uint8_t *p, size_t n, const std::array<uint8_t, N> &prefix)
{
    return n >= N && std::memcmp(p, prefix.data(), N) == 0;
}

template <size_t N>
bool HasAt(const uint8_t *p, size_t n, size_t off, const std::array<uint8_t, N> &marker)
{
    return n >= off + N && std::memcmp(p + off, marker.data(), N) == 0;
}

// the acceptance of a registration and of a service startup differ in nothing (hytera_master.py build_*_reply)
std::optional<Bytes> BuildAcceptance(const uint8_t *p, size_t n)
{
    if (n < 21)
        return std::nullopt;
    Bytes reply(p, p + n);
    reply[4] = uint8_t(reply[4] + 1);
    reply[13] = 0x01;
    reply[14] = 0x01;
    reply[15] = 0x5a;
    reply.push_back(0x01);
    return reply;
}

} // namespace

uint16_t HyteraServicePort(uint16_t p2pPort, unsigned pair, EHyteraSocket s)
{
    switch (s)
    {
    case EHyteraSocket::DMR:  return uint16_t(p2pPort + 1 + 2 * pair);
    case EHyteraSocket::RDAC: return uint16_t(p2pPort + 2 + 2 * pair);
    default:                  return p2pPort;
    }
}

std::optional<uint8_t> P2pCommandType(const uint8_t *p, size_t n)
{
    if (n < P2P_MIN_COMMAND_LEN || !StartsWith(p, n, P2P_COMMAND))
        return std::nullopt;
    return p[P2P_COMMAND_TYPE_OFFSET];
}

bool IsP2pPing(const uint8_t *p, size_t n)
{
    return n >= 15 && HasAt(p, n, 4, P2P_PING_MARKER);
}

bool IsP2pAck(const uint8_t *p, size_t n)
{
    return n >= 9 && HasAt(p, n, 4, P2P_ACK_MARKER);
}

std::optional<Bytes> UnwrapHmtpMedia(const uint8_t *p, size_t n)
{
    if (StartsWith(p, n, HMTP_ROUTED_PREFIX))
    {
        if (n != HMTP_ROUTED_HEADER_LEN + MEDIA_MIN_LEN)
            return std::nullopt;
        return Bytes(p + HMTP_ROUTED_HEADER_LEN, p + n);
    }
    if (StartsWith(p, n, HMTP_PREFIX))
    {
        if (n != HMTP_HEADER_LEN + MEDIA_MIN_LEN)
            return std::nullopt;
        return Bytes(p + HMTP_HEADER_LEN, p + n);
    }
    return std::nullopt;
}

std::optional<Bytes> WrapHmtpMedia(const Bytes &media72)
{
    if (media72.size() != MEDIA_MIN_LEN)
        return std::nullopt;
    Bytes out(HMTP_PREFIX.begin(), HMTP_PREFIX.end());
    out.insert(out.end(), media72.begin(), media72.end());
    return out;
}

std::optional<uint8_t> MediaTimeslot(const uint8_t *p, size_t n)
{
    if (n < MEDIA_MIN_LEN)
        return std::nullopt;
    if (HasAt(p, n, MEDIA_TIMESLOT_OFFSET, TIMESLOT_1))
        return 1;
    if (HasAt(p, n, MEDIA_TIMESLOT_OFFSET, TIMESLOT_2))
        return 2;
    return std::nullopt;
}

std::optional<std::pair<uint32_t, uint32_t>> MediaRadioIds(const uint8_t *p, size_t n)
{
    if (n < MEDIA_MIN_LEN)
        return std::nullopt;
    auto id24 = [p](size_t off) {
        // 32 bit little endian, the ID in the upper 24 bits
        uint32_t v = uint32_t(p[off]) | uint32_t(p[off + 1]) << 8 | uint32_t(p[off + 2]) << 16 | uint32_t(p[off + 3]) << 24;
        return v >> 8;
    };
    return std::make_pair(id24(MEDIA_SOURCE_OFFSET), id24(MEDIA_DESTINATION_OFFSET));
}

std::optional<uint16_t> MediaSlotType(const uint8_t *p, size_t n)
{
    if (n < MEDIA_MIN_LEN)
        return std::nullopt;
    return uint16_t(p[MEDIA_SLOT_TYPE_OFFSET] << 8 | p[MEDIA_SLOT_TYPE_OFFSET + 1]);
}

std::optional<uint8_t> MediaCallType(const uint8_t *p, size_t n)
{
    if (n < MEDIA_MIN_LEN)
        return std::nullopt;
    return p[MEDIA_CALL_TYPE_OFFSET];
}

bool IsDataSlot(uint16_t slot)
{
    return DataSlotDtype(slot).has_value();
}

std::optional<uint32_t> RdacRepeaterId(const uint8_t *p, size_t n)
{
    if (n < RDAC_REPEATER_ID_OFFSET + 3 || !StartsWith(p, n, RDAC_ID_RESPONSE_PREFIX))
        return std::nullopt;
    uint32_t id = uint32_t(p[RDAC_REPEATER_ID_OFFSET]) | uint32_t(p[RDAC_REPEATER_ID_OFFSET + 1]) << 8 |
                  uint32_t(p[RDAC_REPEATER_ID_OFFSET + 2]) << 16;
    if (id == 0)
        return std::nullopt;
    return id;
}

std::optional<Bytes> BuildRegistrationReply(const uint8_t *p, size_t n)
{
    return BuildAcceptance(p, n);
}

std::optional<Bytes> BuildStartupReply(const uint8_t *p, size_t n)
{
    return BuildAcceptance(p, n);
}

std::optional<Bytes> BuildServiceRedirect(const Bytes &startupReply, uint16_t port)
{
    if (startupReply.size() < 17)
        return std::nullopt;
    Bytes r(startupReply.begin(), startupReply.end() - 1);
    r[3] = P2P_COMMAND_REPLY;
    r[4] = P2P_REDIRECT_ID;
    r[12] = 0x42; r[13] = 0xff; r[14] = 0x01; r[15] = 0x00;
    r.insert(r.end(), P2P_REDIRECT_SUFFIX.begin(), P2P_REDIRECT_SUFFIX.end());
    r.push_back(uint8_t(port & 0xff));
    r.push_back(uint8_t(port >> 8));
    return r;
}

std::optional<Bytes> BuildPingReply(const uint8_t *p, size_t n)
{
    if (n < 15)
        return std::nullopt;
    Bytes reply(p, p + n);
    reply[12] = 0xff;
    reply[14] = 0x01;
    return reply;
}

bool IsExpectedServiceFollowupRegistration(bool registered, std::optional<uint32_t> registeredIp, uint32_t host,
                                           std::optional<Clock> negotiatedAt, Clock now)
{
    // deviation from hytera_master.py: the literal 10 s is IDENTITY_WAIT_S
    return registered && registeredIp && negotiatedAt && host == *registeredIp && now - *negotiatedAt <= IDENTITY_WAIT_S;
}

RPT_NS_END
