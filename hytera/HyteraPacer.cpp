// Hytera outbound pacer: queued media at the repeater's 60 ms cadence, a 180 ms start buffer per call
//
// Port of RYSEN hytera_voice.py HyteraOutboundPacer (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
//
// deviation from hytera_voice.py: mark_active and the jitter_depth argument of enqueue are left out. RYSEN uses
// them only for data and for late join (hytera_master.py), which this port does not have.
// deviation from hytera_voice.py: there is no reactor; Enqueue and Poll take the clock, and a delivery uses the
// time of the Poll as Twisted's Clock.seconds() does inside advance.
#include "hytera/HyteraPacer.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "hytera/HyteraConst.h"

RPT_NS_BEGIN

namespace
{
size_t Idx(uint8_t ts) { return size_t(ts) - 1; }

// _is_voice_media: SMS and data bursts are never trimmed
bool IsVoiceMedia(const Bytes &p)
{
    if (p.size() < 20)
        return true;
    const uint16_t slot = uint16_t(p[18] << 8 | p[19]);
    return slot != SLOT_DATA_CSBK && slot != SLOT_DATA_HEADER && slot != SLOT_DATA_BLOCK &&
           slot != SLOT_DATA_BLOCK_34;
}
}

CHyteraPacer::CHyteraPacer(SendFn send, double interval, unsigned jitterDepth, unsigned maxQueue)
    : m_send(std::move(send)), m_interval(interval), m_jitterDepth(jitterDepth),
      m_maxQueue(std::max(1u, maxQueue))
{
}

void CHyteraPacer::ResetSlotState(SSlot &s)
{
    s.queue.clear();
    s.armed = false;
    s.grid = 0.0;
    s.next = 0.0;
    s.lastSent = 0.0;
    s.active = false;
}

void CHyteraPacer::Reset()
{
    for (auto &s : m_slots)
        ResetSlotState(s);
}

void CHyteraPacer::ResetSlot(uint8_t ts)
{
    if (Valid(ts))
        ResetSlotState(m_slots[Idx(ts)]);
}

void CHyteraPacer::SendControl(const Bytes &packet)
{
    m_send(packet);
}

bool CHyteraPacer::IsActive(uint8_t ts) const
{
    return Valid(ts) && m_slots[Idx(ts)].active;
}

size_t CHyteraPacer::Queued(uint8_t ts) const
{
    return Valid(ts) ? m_slots[Idx(ts)].queue.size() : 0;
}

double CHyteraPacer::StepForDepth(const SSlot &s) const
{
    return s.queue.size() > m_jitterDepth ? CATCHUP : m_interval;
}

// schedule the next burst without sub-interval back-to-back delivery
void CHyteraPacer::PlanNextFire(SSlot &s, Clock now, bool terminated)
{
    if (terminated)
    {
        s.active = false;
        s.grid = 0.0;
        if (s.queue.empty())
        {
            s.next = 0.0;
            return;
        }
        s.grid = now + m_jitterDepth * m_interval;
        s.next = s.grid;
        return;
    }
    const double step = StepForDepth(s);
    if (s.grid <= 0.0)
        s.grid = now;
    s.grid += step;
    const double floor = (s.lastSent != 0.0 ? s.lastSent : now) + step;
    double scheduled = std::max(s.grid, floor);
    if (scheduled < now)
        scheduled = floor <= now ? now : floor;
    s.next = scheduled;
}

void CHyteraPacer::Arm(SSlot &s, Clock now)
{
    s.due = now + std::max(0.0, s.next - now);
    s.armed = true;
}

bool CHyteraPacer::Enqueue(uint8_t ts, const Bytes &packet, Clock now)
{
    if (!Valid(ts))
        return false;
    SSlot &s = m_slots[Idx(ts)];
    s.queue.push_back(packet);
    if (IsVoiceMedia(packet))
    {
        while (s.queue.size() > m_maxQueue)
            s.queue.pop_front();
    }
    if (!s.armed)
    {
        // Buffer only at call acquisition. Once RF playout is active, a missing upstream burst must not trigger
        // another 180 ms startup delay in the middle of the call: the pacer never splits a call, the next burst
        // goes out at last_sent + interval, or at once.
        if (s.active)
        {
            s.grid = (s.lastSent != 0.0 ? s.lastSent : now) + m_interval;
            s.next = s.grid >= now ? s.grid : now;
        }
        else
        {
            s.grid = now + m_jitterDepth * m_interval;
            s.next = s.grid;
        }
        Arm(s, now);
    }
    return true;
}

void CHyteraPacer::Deliver(SSlot &s, Clock now)
{
    s.armed = false;
    if (s.queue.empty())
    {
        s.next = 0.0;
        return;
    }
    const Bytes packet = std::move(s.queue.front());
    s.queue.pop_front();
    m_send(packet);
    s.lastSent = now;
    s.active = true;
    const bool terminated = packet.size() >= 20 && uint16_t(packet[18] << 8 | packet[19]) == SLOT_VOICE_LC_TERMINATOR;
    if (!s.queue.empty())
    {
        PlanNextFire(s, now, terminated);
        Arm(s, now);
    }
    else
    {
        s.grid = 0.0;
        s.next = 0.0;
        if (terminated)
            s.active = false;
    }
}

void CHyteraPacer::Poll(Clock now)
{
    for (;;)
    {
        SSlot *due = nullptr;
        for (auto &s : m_slots)
        {
            if (s.armed && s.due <= now && (!due || s.due < due->due))
                due = &s;
        }
        if (!due)
            return;
        Deliver(*due, now);
    }
}

Clock CHyteraPacer::NextDeadline() const
{
    Clock d = std::numeric_limits<Clock>::infinity();
    for (const auto &s : m_slots)
    {
        if (s.armed && s.due < d)
            d = s.due;
    }
    return d;
}

RPT_NS_END
