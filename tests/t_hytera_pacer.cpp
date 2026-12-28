// Hytera outbound pacer
//
// Ports of RYSEN tests/test_hytera_inbound.py (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
//
// Each clock.advance(x) of the Twisted tests becomes now += x; pacer.Poll(now). New: pacer_slots_independent,
// pacer_next_deadline.
#include <cmath>
#include <cstdint>
#include <vector>

#include "core/Dmrd.h"
#include "hytera/HyteraPacer.h"
#include "tests/check.h"

using namespace RPT_NS;

namespace
{

Bytes B(const char *s)
{
    return Bytes(s, s + std::char_traits<char>::length(s));
}

// a 72-byte packet of the given slot type with a tag at byte 26
Bytes Media(uint16_t slot, uint8_t tag)
{
    Bytes p(72, 0);
    p[18] = uint8_t(slot >> 8);
    p[19] = uint8_t(slot & 0xFF);
    p[26] = tag;
    return p;
}

Bytes Voice(uint8_t tag) { return Media(0x7777, tag); }

struct SRun
{
    std::vector<Bytes> sent;
    std::vector<Clock> times;
    Clock now = 0.0;
    CHyteraPacer pacer;
    explicit SRun(double interval = 0.060, unsigned depth = 3, unsigned maxQueue = 8)
        : pacer([this](const Bytes &b) { sent.push_back(b); times.push_back(now); }, interval, depth, maxQueue) {}
    void Advance(double x) { now += x; pacer.Poll(now); }
    std::vector<int> Tags() const
    {
        std::vector<int> t;
        for (const auto &p : sent)
            t.push_back(p[26]);
        return t;
    }
};

}

TEST(pacer_buffers_three_bursts_then_sends_at_sixty_ms)
{
    SRun r;
    for (const char *s : {"a", "b", "c", "d"})
        CHECK(r.pacer.Enqueue(1, B(s), r.now));

    r.Advance(0.179);
    CHECK_EQ(r.sent.size(), size_t(0));
    r.Advance(0.001);
    CHECK(r.sent == (std::vector<Bytes>{B("a")}));
    r.Advance(0.060);
    CHECK(r.sent == (std::vector<Bytes>{B("a"), B("b")}));
    r.Advance(0.060);
    CHECK(r.sent == (std::vector<Bytes>{B("a"), B("b"), B("c")}));
    r.Advance(0.060);
    CHECK(r.sent == (std::vector<Bytes>{B("a"), B("b"), B("c"), B("d")}));
}

TEST(pacer_does_not_rebuffer_after_midcall_underflow)
{
    SRun r;
    r.pacer.Enqueue(1, B("a"), r.now);
    r.Advance(0.180);
    CHECK(r.sent == (std::vector<Bytes>{B("a")}));

    // one missing 60 ms upstream burst after the queue drains: the next available burst is due at once, not
    // after a new 180 ms startup buffer
    r.Advance(0.120);
    r.pacer.Enqueue(1, B("b"), r.now);
    r.Advance(0);
    CHECK(r.sent == (std::vector<Bytes>{B("a"), B("b")}));
}

TEST(pacer_never_shortens_cadence_after_underflow)
{
    SRun r;
    r.pacer.Enqueue(1, B("a"), r.now);
    r.Advance(0.180);
    r.Advance(0.030);
    r.pacer.Enqueue(1, B("b"), r.now);
    r.Advance(0.029);
    CHECK(r.sent == (std::vector<Bytes>{B("a")}));
    r.Advance(0.001);
    CHECK(r.sent == (std::vector<Bytes>{B("a"), B("b")}));
}

TEST(pacer_never_sends_voice_bursts_back_to_back)
{
    SRun r(0.060, 3, 12);
    for (uint8_t tag = 1; tag <= 12; tag++)
        r.pacer.Enqueue(1, Voice(tag), r.now);
    r.Advance(0.180);
    while (r.sent.size() < 12)
        r.Advance(0.001);
    for (size_t i = 1; i < r.times.size(); i++)
        CHECK(r.times[i] - r.times[i - 1] > 0.049);
}

TEST(pacer_keeps_grid_under_slow_reactor_without_dropping)
{
    SRun r;
    for (uint8_t tag = 1; tag <= 10; tag++)
    {
        r.pacer.Enqueue(1, Voice(tag), r.now);
        r.Advance(tag == 1 ? 0.180 : 0.061);
    }
    while (r.sent.size() < 10)
        r.Advance(0.061);
    CHECK(r.Tags() == (std::vector<int>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10}));
}

TEST(pacer_drops_only_overflow_when_queue_exceeds_cap)
{
    SRun r(0.060, 3, 4);
    for (uint8_t tag = 1; tag <= 5; tag++)
        CHECK(r.pacer.Enqueue(1, Voice(tag), r.now));

    r.Advance(0.180);
    CHECK(r.Tags() == (std::vector<int>{2}));
    r.Advance(0.060);
    CHECK(r.Tags() == (std::vector<int>{2, 3}));
    r.Advance(0.060);
    CHECK(r.Tags() == (std::vector<int>{2, 3, 4}));
    r.Advance(0.060);
    CHECK(r.Tags() == (std::vector<int>{2, 3, 4, 5}));
}

TEST(pacer_does_not_trim_sms_data_bursts)
{
    SRun r(0.060, 3, 4);
    const uint16_t slots[] = {0x3333, 0x3333, 0x4444, 0x5555, 0x5555, 0x6666};
    uint8_t tag = 1;
    for (uint16_t slot : slots)
        CHECK(r.pacer.Enqueue(1, Media(slot, tag++), r.now));

    r.Advance(0.180);
    CHECK_EQ(r.sent.size(), size_t(1));
    for (int i = 0; i < 5; i++)
        r.Advance(0.060);
    CHECK(r.Tags() == (std::vector<int>{1, 2, 3, 4, 5, 6}));
}

// deviation from hytera_voice.py: voice behind a message does not push its bursts out (RYSEN trims the front)
TEST(pacer_trims_only_voice)
{
    SRun r(0.060, 3, 2);
    CHECK(r.pacer.Enqueue(1, Media(0x4444, 1), r.now));
    for (uint8_t tag = 2; tag <= 4; tag++)
        CHECK(r.pacer.Enqueue(1, Voice(tag), r.now));
    r.Advance(0.180);
    for (int i = 0; i < 4; i++)
        r.Advance(0.060);
    CHECK(r.Tags() == (std::vector<int>{1, 3, 4}));
}

// deviation from hytera_voice.py: nor does voice push out its own header, or the end of a call before it
TEST(pacer_keeps_headers_and_terminators)
{
    SRun r(0.060, 3, 2);
    CHECK(r.pacer.Enqueue(1, Media(0x4444, 1), r.now, 7));
    CHECK(r.pacer.Enqueue(1, Media(0x2222, 2), r.now));
    CHECK(r.pacer.Enqueue(1, Media(0x1111, 3), r.now));
    CHECK(r.pacer.Enqueue(1, Media(0x1111, 4), r.now));   // over the limit, and nothing that may go
    CHECK_EQ(r.pacer.Queued(1), size_t(4));
    for (uint8_t tag = 5; tag <= 7; tag++)
        CHECK(r.pacer.Enqueue(1, Voice(tag), r.now));
    for (int i = 0; i < 20; i++)
        r.Advance(0.060);
    CHECK(r.Tags() == (std::vector<int>{1, 2, 3, 4}));

    // a stream without its header begins with a sync packet
    SRun late(0.060, 3, 2);
    CHECK(late.pacer.Enqueue(1, Media(0x4444, 1), late.now, 7));
    CHECK(late.pacer.Enqueue(1, Media(0xEEEE, 2), late.now));
    for (uint8_t tag = 3; tag <= 5; tag++)
        CHECK(late.pacer.Enqueue(1, Voice(tag), late.now));
    for (int i = 0; i < 20; i++)
        late.Advance(0.060);
    CHECK(late.Tags() == (std::vector<int>{1, 2, 5}));
}

TEST(pacer_knows_the_messages_that_wait)
{
    SRun r;
    CHECK(r.pacer.Enqueue(1, Media(0x4444, 1), r.now, 7));
    CHECK(r.pacer.Enqueue(1, Media(0x5555, 2), r.now, 7));
    CHECK(r.pacer.Enqueue(1, Media(0x4444, 3), r.now, 8));
    CHECK(r.pacer.Enqueue(1, Voice(4), r.now));
    CHECK(r.pacer.Enqueue(2, Media(0x4444, 5), r.now, 9));
    CHECK(r.pacer.Waits(7) && r.pacer.Waits(8) && r.pacer.Waits(9) && !r.pacer.Waits(10));
    r.Advance(0.180);
    CHECK(r.pacer.Waits(7) && !r.pacer.Waits(9));
    r.Advance(0.060);
    CHECK(!r.pacer.Waits(7) && r.pacer.Waits(8));
    // what a slot loses when it starts afresh
    CHECK(r.pacer.ResetSlot(2).empty());
    CHECK(r.pacer.ResetSlot(1) == (std::vector<uint32_t>{8}));
    CHECK(!r.pacer.Waits(8));
    r.pacer.Enqueue(1, Media(0x4444, 1), r.now, 11);
    r.pacer.Enqueue(1, Media(0x5555, 1), r.now, 11);
    r.pacer.Enqueue(2, Media(0x4444, 1), r.now, 12);
    CHECK(r.pacer.Reset() == (std::vector<uint32_t>{11, 12}));
}

TEST(pacer_refuses_data_over_its_limit)
{
    SRun r;
    for (size_t i = 0; i < CHyteraPacer::MAX_DATA; i++)
        CHECK(r.pacer.Enqueue(1, Media(0x5555, 0), r.now, 7));
    CHECK(!r.pacer.Enqueue(1, Media(0x5555, 0), r.now, 8));
    CHECK_EQ(r.pacer.Queued(1), CHyteraPacer::MAX_DATA);
    CHECK(r.pacer.Enqueue(1, Voice(1), r.now));      // voice has its own
    CHECK(r.pacer.Enqueue(2, Media(0x5555, 0), r.now, 8));
}

TEST(pacer_terminator_restores_startup_buffer)
{
    SRun r;
    const Bytes terminator = Media(0x2222, 0);
    r.pacer.Enqueue(1, B("a"), r.now);
    r.Advance(0.180);
    r.pacer.Enqueue(1, terminator, r.now);
    r.pacer.Enqueue(1, B("new-call"), r.now);
    r.Advance(0.059);
    CHECK(r.sent == (std::vector<Bytes>{B("a")}));
    r.Advance(0.001);
    CHECK(r.sent == (std::vector<Bytes>{B("a"), terminator}));
    r.Advance(0.179);
    CHECK(r.sent == (std::vector<Bytes>{B("a"), terminator}));
    r.Advance(0.001);
    CHECK(r.sent == (std::vector<Bytes>{B("a"), terminator, B("new-call")}));
}

TEST(pacer_slots_independent)
{
    SRun r;
    r.pacer.Enqueue(1, Voice(1), 0.0);
    r.pacer.Enqueue(2, Voice(2), 0.0);
    CHECK_EQ(r.pacer.Queued(1), size_t(1));
    CHECK_EQ(r.pacer.Queued(2), size_t(1));
    r.pacer.ResetSlot(1);
    CHECK_EQ(r.pacer.Queued(1), size_t(0));
    CHECK_EQ(r.pacer.Queued(2), size_t(1));
    r.Advance(0.180);
    CHECK(r.Tags() == (std::vector<int>{2}));
    CHECK(r.pacer.IsActive(2));
    CHECK(!r.pacer.IsActive(1));

    SRun both;
    both.pacer.Enqueue(1, Voice(1), 0.0);
    both.pacer.Enqueue(2, Voice(2), 0.0);
    both.Advance(0.179);
    CHECK_EQ(both.sent.size(), size_t(0));
    both.Advance(0.001);
    CHECK(both.Tags() == (std::vector<int>{1, 2}));
    CHECK(!both.pacer.Enqueue(3, Voice(3), both.now));
}

TEST(pacer_next_deadline)
{
    SRun r;
    CHECK(std::isinf(r.pacer.NextDeadline()));
    r.pacer.Enqueue(1, Voice(1), 0.0);
    CHECK_EQ(r.pacer.NextDeadline(), 3 * 0.060);
    r.pacer.SendControl(B("ctl"));
    CHECK(r.sent == (std::vector<Bytes>{B("ctl")}));
    r.Advance(0.180);
    CHECK(std::isinf(r.pacer.NextDeadline()));
}
