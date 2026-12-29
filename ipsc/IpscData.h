// IPSC data packets, to a group (opcode 0x83) and private (0x84), <-> DMRD, and their way out to a repeater
//
// The format is the one of dmrgo v2.0.8 (v2/transport/ipsc) and ipsc2mmdvm ccc0c69 (internal/ipsc/translator.go),
// both MIT, Copyright (c) 2023-2026 Jacob McSwain, which have it from captures of an XPR 8400 in both directions.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <random>
#include <vector>

#include "core/DataBurst.h"
#include "core/Dmrd.h"
#include "core/Ns.h"

RPT_NS_BEGIN

// An XPR 8400 drops data that comes within its call hang of about 2 s after voice, and a data call less than about
// 1 s after another: ipsc2mmdvm waits so long (ipsc.call-hang-hold, ipsc.data-hang-hold). The first one is counted
// from the last voice frame of urfd, which goes out up to 0.2 s later
constexpr double DATA_AFTER_VOICE_S = 2.5 + 0.2;
constexpr double DATA_AFTER_DATA_S = 1.2;
constexpr size_t DATA_MAX_QUEUE = 256;   // bursts of messages that wait for one slot

// one per repeater session, next to its CIpscVoice, whose state it does not touch
class CIpscData
{
public:
    explicit CIpscData(uint32_t masterId);

    using SendFn = std::function<void(const Bytes &ipscPacket)>;   // unsigned
    void SetSend(SendFn fn) { m_Send = std::move(fn); }
    void SetColourCode(uint8_t cc) { m_ColourCode = cc; }

    // a data packet of the repeater peerId (auth stripped): its burst, or nothing for one that carries none
    std::optional<SDmrd> Translate(const uint8_t *p, size_t n, uint32_t peerId);

    // a data burst of urfd: at once, or as soon as the repeater takes it. False: too many wait
    bool HandleOutbound(const SDmrd &d, Clock now);
    // urfd sends voice on this slot: what still waits there is dropped. The stream IDs of those messages
    std::vector<uint32_t> VoiceOut(uint8_t ts, Clock now);
    std::vector<uint32_t> Waiting() const;   // the stream IDs of the messages with bursts that wait
    void Poll(Clock now);
    Clock NextDeadline() const;      // +inf when idle

private:
    struct SIn
    {
        bool open = false;
        uint32_t control = 0;        // octets 13 to 16, which name the call
        uint32_t streamId = 0;
    };
    struct SQueued
    {
        Clock due = 0;
        Bytes packet;
        uint32_t streamId = 0;       // 0: the end of a call that broke off, no burst of a message
    };
    struct SOut
    {
        bool open = false;           // a call without its last packet
        bool unit = true;            // private
        uint32_t streamId = 0, control = 0, src = 0, dst = 0;
        uint8_t callSeq = 0, cc = 1;
        bool first = true;
        uint16_t rtpSeq = 0;
        uint32_t rtpTs = 0;
        CDataPacketEnd end;
        Clock free = 0;              // when the next packet may go
        Clock last = 0;              // the last one from urfd
        std::deque<SQueued> queue;
    };

    Bytes Head(SOut &o, uint8_t ts, bool last);
    static void Streams(const SOut &o, std::vector<uint32_t> &out);
    void Queue(SOut &o, Bytes packet, uint32_t streamId, bool last, Clock now);
    void EndCall(uint8_t ts, Clock now);

    uint32_t m_MasterId;
    uint8_t m_ColourCode = 1;
    uint8_t m_Seq = 0, m_CallSeq = 0;
    SendFn m_Send;
    std::array<SIn, 3> m_In{};       // by ts 1 and 2
    std::array<SOut, 3> m_Out{};
    std::mt19937 m_Rng;
};

RPT_NS_END
