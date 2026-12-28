// Hytera outbound pacer: queued media at the repeater's 60 ms cadence, a 180 ms start buffer per call
//
// Port of RYSEN hytera_voice.py HyteraOutboundPacer (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
//
// deviation from hytera_voice.py: the jitter_depth argument of enqueue is left out. RYSEN uses it only for late
// join (hytera_master.py), which this port does not have.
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
uint16_t SlotType(const Bytes &p) { return p.size() < 20 ? 0 : uint16_t(p[18] << 8 | p[19]); }
bool IsVoiceMedia(const Bytes &p)
{
    const uint16_t slot = SlotType(p);
    return slot != SLOT_DATA_CSBK && slot != SLOT_DATA_HEADER && slot != SLOT_DATA_BLOCK &&
           slot != SLOT_DATA_BLOCK_34;
}
// the begin (a sync packet for a stream without its header) and the end of a call: the repeater needs both
bool IsCallBound(const Bytes &p)
{
    const uint16_t slot = SlotType(p);
    return slot == SLOT_VOICE_LC_HEADER || slot == SLOT_HYTERA_SYNC || slot == SLOT_VOICE_LC_TERMINATOR;
}
}

CHyteraPacer::CHyteraPacer(SendFn send, double interval, unsigned jitterDepth, unsigned maxQueue)
    : m_send(std::move(send)), m_interval(interval), m_jitterDepth(jitterDepth),
      m_maxQueue(std::max(1u, maxQueue))
{
}

void CHyteraPacer::ResetSlotState(SSlot &s, std::vector<uint32_t> &dropped)
{
    for (const SQueued &q : s.queue)
        if (q.stream && std::find(dropped.begin(), dropped.end(), q.stream) == dropped.end())
            dropped.push_back(q.stream);
    s.queue.clear();
    s.armed = false;
    s.grid = 0.0;
    s.next = 0.0;
    s.lastSent = 0.0;
    s.active = false;
}

std::vector<uint32_t> CHyteraPacer::Reset()
{
    std::vector<uint32_t> dropped;
    for (auto &s : m_slots)
        ResetSlotState(s, dropped);
    return dropped;
}

std::vector<uint32_t> CHyteraPacer::ResetSlot(uint8_t ts)
{
    std::vector<uint32_t> dropped;
    if (Valid(ts))
        ResetSlotState(m_slots[Idx(ts)], dropped);
    return dropped;
}

void CHyteraPacer::SendControl(const Bytes &packet)
{
    m_send(packet);
}

bool CHyteraPacer::IsActive(uint8_t ts) const
{
    return Valid(ts) && m_slots[Idx(ts)].active;
}

void CHyteraPacer::MarkActive(uint8_t ts, Clock now)
{
    if (!Valid(ts))
        return;
    m_slots[Idx(ts)].active = true;
    m_slots[Idx(ts)].lastSent = now;
}

size_t CHyteraPacer::Queued(uint8_t ts) const
{
    return Valid(ts) ? m_slots[Idx(ts)].queue.size() : 0;
}

bool CHyteraPacer::Waits(uint32_t stream) const
{
    for (const SSlot &s : m_slots)
        if (std::any_of(s.queue.begin(), s.queue.end(), [&](const SQueued &q) { return q.stream == stream; }))
            return true;
    return false;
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

bool CHyteraPacer::Enqueue(uint8_t ts, const Bytes &packet, Clock now, uint32_t stream)
{
    if (!Valid(ts))
        return false;
    SSlot &s = m_slots[Idx(ts)];
    const auto isVoice = [](const SQueued &q) { return IsVoiceMedia(q.packet); };
    // deviation from hytera_voice.py: data has a limit of its own, and what is over it is refused
    if (stream && size_t(std::count_if(s.queue.begin(), s.queue.end(), [](const SQueued &q) { return q.stream != 0; })) >= MAX_DATA)
        return false;
    s.queue.push_back({packet, stream});
    if (IsVoiceMedia(packet))
    {
        // deviation from hytera_voice.py: only voice counts and goes, and of that no header or terminator; RYSEN
        // trims the front, whatever is there
        if (size_t(std::count_if(s.queue.begin(), s.queue.end(), isVoice)) > m_maxQueue)
        {
            const auto it = std::find_if(s.queue.begin(), s.queue.end(), [&](const SQueued &q) { return isVoice(q) && !IsCallBound(q.packet); });
            if (it != s.queue.end())
                s.queue.erase(it);
        }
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
    const Bytes packet = std::move(s.queue.front().packet);
    s.queue.pop_front();
    m_send(packet);
    s.lastSent = now;
    s.active = true;
    const bool terminated = SlotType(packet) == SLOT_VOICE_LC_TERMINATOR;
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
