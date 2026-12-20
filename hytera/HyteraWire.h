// Hytera IP Multi-Site wire helpers: P2P negotiation, HMTP envelopes and the 72-byte media body
//
// Port of RYSEN hytera_const.py (helpers) and hytera_master.py (build_*, RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>

#include "core/Dmrd.h"
#include "core/Ns.h"

RPT_NS_BEGIN

// true if the n bytes at p begin with prefix
template <size_t N>
inline bool StartsWith(const uint8_t *p, size_t n, const std::array<uint8_t, N> &prefix)
{
    return n >= N && std::memcmp(p, prefix.data(), N) == 0;
}

enum class EHyteraSocket : uint8_t { P2P, DMR, RDAC };

// P2P port p2p, then DMR p2p+1+2*pair and RDAC p2p+2+2*pair of repeater pair number "pair"
uint16_t HyteraServicePort(uint16_t p2pPort, unsigned pair, EHyteraSocket s);

// P2P negotiation command type, nullopt for other packets
std::optional<uint8_t> P2pCommandType(const uint8_t *p, size_t n);
bool IsP2pPing(const uint8_t *p, size_t n);
bool IsP2pAck(const uint8_t *p, size_t n);

// the 72-byte HR106x media body of an HMTP packet, nullopt for another packet
std::optional<Bytes> UnwrapHmtpMedia(const uint8_t *p, size_t n);
// one standard media body for direct HR106x delivery, nullopt unless it is 72 bytes
std::optional<Bytes> WrapHmtpMedia(const Bytes &media72);

// media packet fields, nullopt for a packet under 72 bytes (or without a known marker)
std::optional<uint8_t> MediaTimeslot(const uint8_t *p, size_t n);                        // 1 or 2
std::optional<std::pair<uint32_t, uint32_t>> MediaRadioIds(const uint8_t *p, size_t n);   // (source, destination), 24 bit
std::optional<uint16_t> MediaSlotType(const uint8_t *p, size_t n);                       // big endian at 18
std::optional<uint8_t> MediaCallType(const uint8_t *p, size_t n);                        // private / group marker
bool IsDataSlot(uint16_t slot);                                                          // 3333, 4444, 5555, 6666

// 24-bit repeater ID (little endian at 18) of the RDAC identity response, nullopt if zero or another packet
std::optional<uint32_t> RdacRepeaterId(const uint8_t *p, size_t n);

// the master's answers (nullopt for a packet that is too short)
std::optional<Bytes> BuildRegistrationReply(const uint8_t *p, size_t n);
std::optional<Bytes> BuildStartupReply(const uint8_t *p, size_t n);
std::optional<Bytes> BuildServiceRedirect(const Bytes &startupReply, uint16_t port);
std::optional<Bytes> BuildPingReply(const uint8_t *p, size_t n);

// the RD985's normal second registration after the redirects: same host, within IDENTITY_WAIT_S of the negotiation.
// Hosts are IPv4 addresses in host order.
bool IsExpectedServiceFollowupRegistration(bool registered, std::optional<uint32_t> registeredIp, uint32_t host,
                                           std::optional<Clock> negotiatedAt, Clock now);

RPT_NS_END
