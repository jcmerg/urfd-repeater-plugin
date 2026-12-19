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

    using SendFn = std::function<void(const Bytes &media72)>;
    explicit CHyteraPacer(SendFn send, double interval = INTERVAL, unsigned jitterDepth = JITTER_DEPTH,
                          unsigned maxQueue = MAX_QUEUE);

    void Reset();
    void ResetSlot(uint8_t ts);
    void SendControl(const Bytes &packet);   // at once, not paced
    bool IsActive(uint8_t ts) const;
    // false for a slot other than 1 and 2
    bool Enqueue(uint8_t ts, const Bytes &packet, Clock now);
    // fires every delivery due at or before now, in due order (Twisted's Clock.advance)
    void Poll(Clock now);
    Clock NextDeadline() const;              // +inf when nothing is armed
    size_t Queued(uint8_t ts) const;

private:
    struct SSlot
    {
        std::deque<Bytes> queue;
        bool armed = false;
        Clock due = 0.0;
        double grid = 0.0;
        double next = 0.0;
        double lastSent = 0.0;   // 0.0 is "none", as Python's `or` reads it
        bool active = false;
    };

    static bool Valid(uint8_t ts) { return ts == 1 || ts == 2; }
    void ResetSlotState(SSlot &s);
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
