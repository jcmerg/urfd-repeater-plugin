// Hytera outbound pacer: queued media at the repeater's 60 ms cadence, a 180 ms start buffer per call
//
// Port of RYSEN hytera_voice.py HyteraOutboundPacer (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <utility>
#include <vector>

#include "core/Dmrd.h"
#include "core/Ns.h"

RPT_NS_BEGIN

// one per repeater session, slots 1 and 2. A slot's callLater becomes a due time that Poll fires.
class CHyteraPacer
{
public:
    // OUTBOUND_INTERVAL, OUTBOUND_JITTER_DEPTH, OUTBOUND_MAX_QUEUE and OUTBOUND_CATCHUP_INTERVAL: only here
    static constexpr double INTERVAL     = 0.060;
    static constexpr unsigned JITTER_DEPTH = 3;
    static constexpr unsigned MAX_QUEUE  = 8;
    static constexpr double CATCHUP      = 0.050;
    static constexpr size_t MAX_DATA     = 256;    // bursts of messages in one slot's queue

    using SendFn = std::function<void(const Bytes &media72)>;
    explicit CHyteraPacer(SendFn send, double interval = INTERVAL, unsigned jitterDepth = JITTER_DEPTH,
                          unsigned maxQueue = MAX_QUEUE);

    // what waits is dropped; the streams of the messages among it
    std::vector<uint32_t> Reset();
    std::vector<uint32_t> ResetSlot(uint8_t ts);
    void SendControl(const Bytes &packet);   // at once, not paced
    bool IsActive(uint8_t ts) const;
    void MarkActive(uint8_t ts, Clock now);  // a control send begins RF playout
    // stream: of a message, 0 for voice. False for a slot other than 1 and 2 and for data over MAX_DATA
    bool Enqueue(uint8_t ts, const Bytes &packet, Clock now, uint32_t stream = 0);
    // fires every delivery due at or before now, in due order (Twisted's Clock.advance)
    void Poll(Clock now);
    Clock NextDeadline() const;              // +inf when nothing is armed
    size_t Queued(uint8_t ts) const;
    bool Waits(uint32_t stream) const;       // a burst of this message is in a queue

private:
    struct SQueued
    {
        Bytes packet;
        uint32_t stream = 0;
    };
    struct SSlot
    {
        std::deque<SQueued> queue;
        bool armed = false;
        Clock due = 0.0;
        double grid = 0.0;
        double next = 0.0;
        double lastSent = 0.0;   // 0.0 is "none", as Python's `or` reads it
        bool active = false;
    };

    static bool Valid(uint8_t ts) { return ts == 1 || ts == 2; }
    static void ResetSlotState(SSlot &s, std::vector<uint32_t> &dropped);
    double StepForDepth(const SSlot &s) const;
    void PlanNextFire(SSlot &s, Clock now, bool terminated);
    void Arm(SSlot &s, Clock now);
    void Deliver(SSlot &s, Clock now);

    SendFn m_send;
    double m_interval;
    unsigned m_jitterDepth;
    size_t m_maxQueue;
    std::array<SSlot, 2> m_slots;
};

RPT_NS_END
