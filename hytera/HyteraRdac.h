// Hytera RDAC: identity and channel metadata, live slot RSSI and the identification exchange
//
// Port of RYSEN hytera_rdac_meta.py and the RDAC part of hytera_master.py (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "core/Dmrd.h"
#include "core/Ns.h"

RPT_NS_BEGIN

// strings are UTF-8
struct SRdacIdentity { uint32_t repeaterId; std::string firmware, callsign, hardware, serial; };
struct SRdacChannel  { uint8_t modeRaw; uint32_t txHz, rxHz; };
struct SRdacRssi     { uint32_t repeaterId; uint8_t ts1, ts2; };
struct SRdacMeta     { std::string firmware, callsign, hardware, serial; std::optional<SRdacChannel> channel; };

std::optional<SRdacIdentity> ParseRdacIdentity(const uint8_t *p, size_t n);
std::optional<SRdacChannel>  ParseRdacChannel(const uint8_t *p, size_t n);

// 16 bit one's complement sum of the HRNP datagram with its checksum field zeroed, nullopt under 12 bytes
std::optional<uint16_t> HrnpChecksum(const Bytes &packet);
Bytes BuildHrnpAck(uint16_t seq);
Bytes BuildRdacRssiRequest(uint16_t seq);
// the RSSI byte (-dBm) of a reading, 0 outside the -150..-30 window
uint8_t RdacRssiByte(float dbm);
std::optional<SRdacRssi> ParseRdacRssi(const uint8_t *p, size_t n);

// One per session: the RDAC state of RYSEN's HyteraMasterMixin
class CHyteraRdac
{
public:
    using SendFn = std::function<void(const Bytes &)>;   // to the session's RDAC endpoint

    explicit CHyteraRdac(SendFn send);

    enum class EEvent { NONE, ID, IDENTITY, COMPLETE };

    // hytera_rdac_received after the address check. At step 3 it always returns ID (configured or not): the master
    // compares the ID and calls AcceptId() or ends the session. peerId serves only the repeater-ID match of an
    // RSSI reply (0 = none known).
    EEvent Received(const uint8_t *p, size_t n, bool identify, uint32_t peerId);
    void AcceptId();                 // after EEvent::ID: sends RDAC_STEP3_REQUEST and goes to step 4
    void PollRssi(Clock now);
    void Restart();                  // step 0, meta and live state cleared
    uint32_t RepeaterId() const { return m_repeaterId; }   // of the last EEvent::ID, 0 while none was seen
    int Step() const { return m_step; }
    const SRdacMeta &Meta() const { return m_meta; }
    uint8_t Rssi(uint8_t ts) const;  // the RSSI byte (-dBm) of the slot, 0 = none

private:
    EEvent Advance(const uint8_t *p, size_t n);
    void NoteTransportAck(const uint8_t *p, size_t n);
    void NoteCallState(const uint8_t *p, size_t n);
    void NoteRssi(const uint8_t *p, size_t n, uint32_t peerId);

    static constexpr uint16_t FIRST_SEQUENCE = 0x16;   // the first poll number of the capture

    SendFn m_send;
    int m_step = 0;
    uint32_t m_repeaterId = 0;
    SRdacMeta m_meta;
    uint16_t m_seq = FIRST_SEQUENCE;
    std::optional<uint16_t> m_lastPoll;
    bool m_rssiReady = false;
    Clock m_polledAt = 0.0;
    uint8_t m_rssi[2] = {0, 0};
};

RPT_NS_END
