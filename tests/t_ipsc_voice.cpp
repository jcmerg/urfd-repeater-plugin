// IPSC voice translator and 60 ms pacer
//
// Ports of RYSEN tests/test_ipsc_outbound.py, tests/test_ipsc_private_voice.py and tests/test_ipsc_phase1.py
// (RYSEN 4af599c, GPLv3), Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>.
// The fake Twisted reactor becomes the now argument of HandleOutbound/Poll. Packets that RYSEN's
// handle_outbound returns go out through the send callback here, so the counts include them.
#include "tests/check.h"

#include <cmath>
#include <deque>
#include <fstream>
#include <sstream>
#include <string>

#include "core/AmbeConv.h"
#include "core/Bptc.h"
#include "core/ColourCode.h"
#include "core/Dmrd.h"
#include "ipsc/IpscConst.h"
#include "ipsc/IpscVoice.h"

using namespace RPT_NS;

// white-box access for the tests that look into RYSEN's private state
RPT_NS_BEGIN
struct CIpscVoiceProbe
{
    static std::optional<uint32_t> &OutStreamId(CIpscVoice &v, int ts) { return v.m_OutStreamId[ts]; }
    static std::optional<uint32_t> &DelHbpStream(CIpscVoice &v, int ts) { return v.m_DelHbpStream[ts]; }
    static bool HasPendingTerm(CIpscVoice &v, int ts) { return v.m_DelPendingTerm[ts].has_value(); }
    static uint8_t &DelStreamCtr(CIpscVoice &v) { return v.m_DelStreamCtr; }
    static uint8_t PeerCallType(CIpscVoice &v) { return v.m_PeerCallType; }
    static uint8_t PeerPrivateCallType(CIpscVoice &v) { return v.m_PeerPrivateCallType; }
    static std::array<uint8_t, 4> PeerCallCtrl(CIpscVoice &v) { return v.m_PeerCallCtrl; }
    static int DelBurstPos(CIpscVoice &v, int ts) { return v.m_DelBurstPos[ts]; }
    static void Queue(CIpscVoice &v, int ts, uint8_t pos)
    {
        CIpscVoice::SQueued q;
        q.pos = pos;
        q.ambe.fill(pos);
        v.m_DelBuf[ts].push_back(q);
    }
    static std::vector<uint8_t> QueuedPositions(CIpscVoice &v, int ts)
    {
        std::vector<uint8_t> out;
        for (const auto &q : v.m_DelBuf[ts])
            out.push_back(q.pos);
        return out;
    }
    static void TrimDeliveryBacklog(CIpscVoice &v, int ts) { v.TrimDeliveryBacklog(ts); }
};
RPT_NS_END

namespace
{

const uint32_t MASTER_ID = 9999999;
const uint32_t PEER = 123456;
const uint32_t SRC = 1234567;
const uint32_t DST = 9001;

void Put24(uint8_t *p, uint32_t v) { p[0] = uint8_t(v >> 16); p[1] = uint8_t(v >> 8); p[2] = uint8_t(v); }
void Put32(uint8_t *p, uint32_t v) { p[0] = uint8_t(v >> 24); Put24(p + 1, v); }
uint32_t Get24(const uint8_t *p) { return (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2]; }
uint32_t Get32(const uint8_t *p) { return (uint32_t(p[0]) << 24) | Get24(p + 1); }

// _make_head_packet / _make_voice_packet and the slot packets of the RYSEN tests
Bytes MakePacket(uint8_t opcode, int ts, uint8_t burstType, size_t len, bool callInfoTs = true, uint32_t peer = PEER)
{
    Bytes p(len, 0);
    p[0] = opcode;
    Put32(&p[1], peer);
    p[5] = 0x42;
    Put24(&p[6], SRC);
    Put24(&p[9], DST);
    if (ts == 2 && callInfoTs)
        p[17] = TS_CALL_MSK;
    p[GV_BURST_TYPE_OFF] = burstType;
    if (len >= 33 && burstType != VOICE_HEAD && burstType != VOICE_TERM)
        p[32] = 0x16;
    return p;
}

Bytes Head(uint8_t opcode = GROUP_VOICE, int ts = 2) { return MakePacket(opcode, ts, VOICE_HEAD, 31); }
Bytes Term(uint8_t opcode = GROUP_VOICE, int ts = 2) { return MakePacket(opcode, ts, VOICE_TERM, 31); }
// the outbound tests leave the call info byte 0 on their slot packets
Bytes Slot(uint8_t opcode = GROUP_VOICE, int ts = 2, bool callInfoTs = false)
{
    return MakePacket(opcode, ts, ts == 2 ? SLOT2_VOICE : SLOT1_VOICE, 52, callInfoTs);
}

std::optional<SDmrd> Tr(CIpscVoice &tr, const Bytes &p, int ts, bool priv = false)
{
    return tr.Translate(p.data(), p.size(), uint8_t(ts), p[GV_BURST_TYPE_OFF], priv, Get32(&p[1]));
}

struct SSent
{
    std::vector<Bytes> pkts;
    void Attach(CIpscVoice &tr) { tr.SetSend([this](const Bytes &b) { pkts.push_back(b); }); }
};

bool Near(double a, double b) { return std::fabs(a - b) < 1e-9; }

// the bits 116..147 of a DMRD payload: the 32 LC bits of the embedded signalling
std::array<uint8_t, 4> EmbFragment(const std::array<uint8_t, 33> &payload)
{
    std::array<uint8_t, 4> f{};
    for (int i = 0; i < 32; i++)
        if (payload[(116 + i) / 8] & (0x80 >> ((116 + i) % 8)))
            f[i / 8] |= uint8_t(0x80 >> (i % 8));
    return f;
}

void SetEmbFragment(std::array<uint8_t, 33> &payload, const std::array<uint8_t, 4> &f)
{
    for (int i = 0; i < 32; i++)
    {
        const int b = 116 + i;
        const uint8_t m = uint8_t(0x80 >> (b % 8));
        if (f[i / 8] & (0x80 >> (i % 8)))
            payload[b / 8] |= m;
        else
            payload[b / 8] &= uint8_t(~m);
    }
}

std::array<uint8_t, 9> VoiceLc(uint32_t dst, uint32_t src)
{
    std::array<uint8_t, 9> lc{0x00, 0x00, 0x20};   // RYSEN const.py LC_OPT
    Put24(&lc[3], dst);
    Put24(&lc[6], src);
    return lc;
}

// mk_voice.py pkt_gen: one of its three voice header DMRDs (_slot is 0 based there: 1 is TS2)
SDmrd PktGenHead(uint32_t rfSrc, uint32_t dstId, uint32_t peer, int slot0, bool privateCall)
{
    SDmrd d;
    d.src = rfSrc;
    d.dst = dstId;
    d.rptr = peer;
    d.slot = slot0 ? 2 : 1;
    d.unit = privateCall;
    d.frameType = 2;
    d.dtypeVseq = 1;
    d.streamId = 0x0BADCAFE;
    d.payload = BptcBuildBurst(VoiceLc(dstId, rfSrc), 1);
    return d;
}

std::array<uint8_t, 19> SilenceIpsc()
{
    const std::array<uint8_t, 9> s72 = {0xAC, 0xAA, 0x40, 0x20, 0x00, 0x44, 0x40, 0x80, 0x80};
    const auto s49 = Ambe72To49(s72);
    std::array<uint8_t, 19> out{};
    JoinIpscAmbe({s49, s49, s49}, out.data());
    return out;
}

}   // namespace

// ---- test_ipsc_outbound.py ----

// deviation from ipsc_voice.py: a callback late by less than a slot keeps the cadence (RYSEN: 1.005 -> 1.065)
TEST(paced_deadline_does_not_accumulate_callback_cost)
{
    CHECK(Near(PacedNextDeadline(1.000, 1.005), 1.060));
    CHECK(Near(PacedNextDeadline(1.000, 1.059), 1.060));
    CHECK(Near(PacedNextDeadline(1.000, 1.119), 1.179));
    CHECK(Near(PacedNextDeadline(1.000, 1.121), 1.181));
}

TEST(encode_head_produces_54_byte_packet)
{
    CIpscVoice tr(MASTER_ID);
    auto dmrd = Tr(tr, Head(), 2);
    CHECK(dmrd.has_value());
    if (!dmrd)
        return;
    CHECK_EQ(BuildDmrd(*dmrd).size(), size_t(55));

    auto out = tr.Encode(*dmrd);
    CHECK(out.has_value());
    if (!out)
        return;
    CHECK_EQ(out->size(), GV_HEAD_LEN);
    CHECK_EQ((*out)[0], GROUP_VOICE);
    CHECK_EQ(Get32(&(*out)[1]), MASTER_ID);
    CHECK_EQ(Get24(&(*out)[6]), SRC);
    CHECK_EQ(Get24(&(*out)[9]), DST);
    CHECK_EQ((*out)[GV_BURST_TYPE_OFF], VOICE_HEAD);
    CHECK_EQ((*out)[31], 0x80);
}

TEST(inbound_stream_identity_includes_ipsc_peer)
{
    CIpscVoice tr(MASTER_ID);
    auto first = Tr(tr, Head(), 2);
    Bytes second_head = Head();
    Put32(&second_head[1], 0x01020304);
    auto second = Tr(tr, second_head, 2);
    CHECK(first && second);
    if (!first || !second)
        return;
    CHECK(first->streamId != second->streamId);
    CHECK_EQ(second->rptr, 0x01020304u);

    // the old peer's terminator does not end the new peer's stream
    CHECK(!Tr(tr, Term(), 2).has_value());
    Bytes slot = Slot();
    Put32(&slot[1], 0x01020304);
    auto v = Tr(tr, slot, 2);
    CHECK(v.has_value());
    if (v)
        CHECK_EQ(v->streamId, second->streamId);
}

TEST(encode_term_after_stream)
{
    CIpscVoice tr(MASTER_ID);
    CHECK(Tr(tr, Head(), 2).has_value());
    auto term = Tr(tr, Term(), 2);
    CHECK(term.has_value());
    if (!term)
        return;
    auto out = tr.Encode(*term);
    CHECK(out.has_value());
    if (!out)
        return;
    CHECK_EQ(out->size(), GV_HEAD_LEN);
    CHECK_EQ((*out)[GV_BURST_TYPE_OFF], VOICE_TERM);
    CHECK_EQ((*out)[51], 0x12);
}

TEST(encode_voice_slot_produces_52_byte_packet)
{
    CIpscVoice tr(MASTER_ID);
    Tr(tr, Head(), 2);
    auto dmrd = Tr(tr, Slot(), 2);
    CHECK(dmrd.has_value());
    if (!dmrd)
        return;
    auto out = tr.Encode(*dmrd);
    CHECK(out.has_value());
    if (!out)
        return;
    CHECK_EQ(out->size(), GV_VOICE_LEN);
    CHECK_EQ((*out)[GV_BURST_TYPE_OFF], SLOT2_VOICE);
    CHECK_EQ((*out)[31], 0x14);
    CHECK_EQ((*out)[32], 0x40);
}

TEST(handle_outbound_buffers_voice)
{
    CIpscVoice tr(MASTER_ID);
    SSent sent;
    sent.Attach(tr);
    auto head = Tr(tr, Head(), 2);
    tr.HandleOutbound(*head, 0.0);
    CHECK_EQ(sent.pkts.size(), size_t(1));   // HEAD goes out at once
    auto voice = Tr(tr, Slot(), 2);
    CHECK(voice.has_value());
    tr.HandleOutbound(*voice, 0.0);
    CHECK_EQ(sent.pkts.size(), size_t(1));   // voice is buffered
}

TEST(handle_outbound_skips_duplicate_head)
{
    CIpscVoice tr(MASTER_ID);
    SSent sent;
    sent.Attach(tr);
    auto head = Tr(tr, Head(), 2);
    tr.HandleOutbound(*head, 0.0);
    CHECK_EQ(sent.pkts.size(), size_t(1));
    tr.HandleOutbound(*head, 0.0);
    CHECK_EQ(sent.pkts.size(), size_t(1));
}

TEST(term_drains_buffered_voice_at_cadence)
{
    CIpscVoice tr(MASTER_ID);
    SSent sent;
    sent.Attach(tr);
    tr.HandleOutbound(*Tr(tr, Head(), 2), 0.0);
    tr.HandleOutbound(*Tr(tr, Slot(), 2), 0.0);
    tr.HandleOutbound(*Tr(tr, Term(), 2), 0.0);
    CHECK_EQ(sent.pkts.size(), size_t(1));   // only the HEAD, no TERM yet

    // the two paced slots: queued voice, then terminator
    tr.Poll(0.119);
    CHECK_EQ(sent.pkts.size(), size_t(1));
    tr.Poll(0.120);
    CHECK_EQ(sent.pkts.size(), size_t(2));
    CHECK_EQ(sent.pkts.back().size(), GV_VOICE_LEN);
    for (const auto &p : sent.pkts)
        CHECK(p[GV_BURST_TYPE_OFF] != VOICE_TERM);

    tr.Poll(0.180);
    CHECK_EQ(sent.pkts.size(), size_t(3));
    CHECK_EQ(sent.pkts.back()[GV_BURST_TYPE_OFF], VOICE_TERM);
}

TEST(jitter_queue_preserves_wrapped_superframe_order)
{
    CIpscVoice tr(MASTER_ID);
    for (uint8_t pos : {4, 5, 0, 1, 2, 3, 4})
        CIpscVoiceProbe::Queue(tr, 2, pos);
    CHECK((CIpscVoiceProbe::QueuedPositions(tr, 2) == std::vector<uint8_t>{4, 5, 0, 1, 2, 3, 4}));
    CHECK_EQ(CIpscVoiceProbe::QueuedPositions(tr, 2).size(), size_t(7));
}

TEST(jitter_queue_bounds_latency_at_superframe_boundary)
{
    CIpscVoice tr(MASTER_ID);
    for (int index = 0; index < 30; index++)
    {
        CIpscVoiceProbe::Queue(tr, 2, uint8_t(index % 6));
        CIpscVoiceProbe::TrimDeliveryBacklog(tr, 2);
    }
    const auto q = CIpscVoiceProbe::QueuedPositions(tr, 2);
    CHECK(q.size() <= 12);
    CHECK(!q.empty() && q[0] == 0);
    CHECK_EQ(CIpscVoiceProbe::DelBurstPos(tr, 2), 0);
}

TEST(new_head_closes_prior_deferred_stream)
{
    CIpscVoice tr(MASTER_ID);
    SSent sent;
    sent.Attach(tr);
    auto head = Tr(tr, Head(), 2);
    tr.HandleOutbound(*head, 0.0);
    tr.HandleOutbound(*Tr(tr, Slot(), 2), 0.0);
    const size_t before = sent.pkts.size();
    tr.HandleOutbound(*Tr(tr, Term(), 2), 0.0);
    CHECK_EQ(sent.pkts.size(), before);

    SDmrd newHead = *head;
    newHead.streamId = 0x12345678;
    tr.HandleOutbound(newHead, 0.0);
    // RYSEN returns the new HEAD after it sent the old TERM: here both go through the callback
    CHECK_EQ(sent.pkts.size(), before + 2);
    CHECK_EQ(sent.pkts[sent.pkts.size() - 2][GV_BURST_TYPE_OFF], VOICE_TERM);
    CHECK_EQ(sent.pkts.back()[GV_BURST_TYPE_OFF], VOICE_HEAD);
    CHECK(CIpscVoiceProbe::DelHbpStream(tr, 2) == std::optional<uint32_t>(0x12345678));
    CHECK(!CIpscVoiceProbe::HasPendingTerm(tr, 2));
}

TEST(headerless_new_voice_closes_prior_deferred_stream)
{
    CIpscVoice tr(MASTER_ID);
    SSent sent;
    sent.Attach(tr);
    tr.HandleOutbound(*Tr(tr, Head(), 2), 0.0);
    auto voice = Tr(tr, Slot(), 2);
    tr.HandleOutbound(*voice, 0.0);
    const size_t before = sent.pkts.size();
    tr.HandleOutbound(*Tr(tr, Term(), 2), 0.0);
    CHECK_EQ(sent.pkts.size(), before);

    SDmrd newVoice = *voice;
    newVoice.streamId = 0x87654321;
    tr.HandleOutbound(newVoice, 0.0);
    CHECK_EQ(sent.pkts.size(), before + 1);
    CHECK_EQ(sent.pkts.back()[GV_BURST_TYPE_OFF], VOICE_TERM);
    CHECK(CIpscVoiceProbe::DelHbpStream(tr, 2) == std::optional<uint32_t>(0x87654321));
    CHECK(!CIpscVoiceProbe::HasPendingTerm(tr, 2));
}

TEST(stale_term_cannot_close_replacement_stream)
{
    CIpscVoice tr(MASTER_ID);
    SSent sent;
    sent.Attach(tr);
    auto oldHead = Tr(tr, Head(), 2);
    tr.HandleOutbound(*oldHead, 0.0);
    auto oldTerm = Tr(tr, Term(), 2);

    SDmrd newHead = *oldHead;
    newHead.streamId = 0xAABBCCDD;
    const size_t before = sent.pkts.size();
    tr.HandleOutbound(newHead, 0.0);
    CHECK(sent.pkts.size() > before);
    CHECK_EQ(sent.pkts.back()[GV_BURST_TYPE_OFF], VOICE_HEAD);
    const size_t sentBeforeStale = sent.pkts.size();

    tr.HandleOutbound(*oldTerm, 0.0);
    CHECK_EQ(sent.pkts.size(), sentBeforeStale);
    CHECK(CIpscVoiceProbe::DelHbpStream(tr, 2) == std::optional<uint32_t>(0xAABBCCDD));
    CHECK(!CIpscVoiceProbe::HasPendingTerm(tr, 2));
}

TEST(delivery_does_not_catch_up_in_a_burst_after_reactor_stall)
{
    CIpscVoice tr(MASTER_ID);
    SSent sent;
    sent.Attach(tr);
    Clock clock = 0.0;
    tr.HandleOutbound(*Tr(tr, Head(), 2), clock);
    const size_t head = sent.pkts.size();   // RYSEN returns the HEAD instead of sending it
    for (int i = 0; i < 5; i++)
        tr.HandleOutbound(*Tr(tr, Slot(), 2), clock);

    clock += 0.12;
    tr.Poll(clock);
    CHECK_EQ(sent.pkts.size() - head, size_t(1));

    // a late poll emits one slot, then the next slot is 60 ms from now instead of draining overdue ones
    clock += 0.50;
    tr.Poll(clock);
    CHECK_EQ(sent.pkts.size() - head, size_t(2));
    CHECK(Near(tr.NextDeadline(), clock + 0.060));
    clock += 0.059;
    tr.Poll(clock);
    CHECK_EQ(sent.pkts.size() - head, size_t(2));
    clock += 0.001;
    tr.Poll(clock);
    CHECK_EQ(sent.pkts.size() - head, size_t(3));
}

TEST(pkt_gen_private_call_flag)
{
    const SDmrd head = PktGenHead(DST, SRC, PEER, 1, true);
    CHECK(BuildDmrd(head)[15] & HBPF_UNIT_CALL);
}

TEST(encode_keeps_wrapped_call_seq_zero)
{
    // call_seq 0 is assigned, not empty, so a repeated head must not take a new one
    CIpscVoice tr(MASTER_ID);
    CIpscVoiceProbe::DelStreamCtr(tr) = 255;
    const SDmrd head = PktGenHead(SRC, DST, PEER, 1, false);
    auto headPkt = tr.Encode(head);
    CHECK(headPkt.has_value());
    if (!headPkt)
        return;
    CHECK_EQ((*headPkt)[GV_CALL_SEQ_OFF], 0);
    CHECK(!tr.Encode(head).has_value());

    SDmrd voice = head;
    voice.frameType = 0;
    voice.dtypeVseq = 1;
    auto voicePkt = tr.Encode(voice);
    CHECK(voicePkt.has_value());
    if (voicePkt)
        CHECK_EQ((*voicePkt)[GV_CALL_SEQ_OFF], 0);
}

TEST(learn_peer_header)
{
    CIpscVoice tr(MASTER_ID);
    // the RYSEN sample with test IDs: peer 123456, source 1234567, destination 9001
    const Bytes sample = {0x80, 0x00, 0x01, 0xE2, 0x40, 0x14, 0x12, 0xD6, 0x87, 0x00, 0x23, 0x29,
                          0x02, 0x00, 0x00, 0x2E, 0x39, 0x20,
                          0x80, 0xDD, 0xC6, 0x18, 0x22, 0x6C, 0xC7, 0xF7, 0x00, 0x00, 0x00, 0x00, 0x01};
    tr.LearnPeerHeader(sample.data(), sample.size(), false);
    CHECK_EQ(CIpscVoiceProbe::PeerCallType(tr), 0x02);
    CHECK((CIpscVoiceProbe::PeerCallCtrl(tr) == std::array<uint8_t, 4>{0x00, 0x00, 0x2E, 0x39}));
}

// ---- test_ipsc_private_voice.py ----

TEST(inbound_private_sets_unit_flag_ts1)
{
    CIpscVoice tr(MASTER_ID);
    auto dmrd = Tr(tr, Head(PRIVATE_VOICE, 1), 1, true);
    CHECK(dmrd.has_value());
    if (!dmrd)
        return;
    const Bytes b = BuildDmrd(*dmrd);
    CHECK_EQ(b.size(), size_t(55));
    CHECK(b[15] & HBPF_UNIT_CALL);
    CHECK(!(b[15] & HBPF_TGID_TS2));
}

TEST(inbound_private_sets_unit_flag_ts2)
{
    CIpscVoice tr(MASTER_ID);
    auto dmrd = Tr(tr, Head(PRIVATE_VOICE, 2), 2, true);
    CHECK(dmrd.has_value());
    if (!dmrd)
        return;
    const Bytes b = BuildDmrd(*dmrd);
    CHECK(b[15] & HBPF_UNIT_CALL);
    CHECK(b[15] & HBPF_TGID_TS2);
}

TEST(inbound_group_no_unit_flag)
{
    CIpscVoice tr(MASTER_ID);
    auto dmrd = Tr(tr, Head(GROUP_VOICE, 2), 2, false);
    CHECK(dmrd.has_value());
    if (dmrd)
        CHECK(!(BuildDmrd(*dmrd)[15] & HBPF_UNIT_CALL));
}

TEST(encode_private_head_ts1)
{
    CIpscVoice tr(MASTER_ID);
    auto dmrd = Tr(tr, Head(PRIVATE_VOICE, 1), 1, true);
    auto out = tr.Encode(*dmrd);
    CHECK(out.has_value());
    if (!out)
        return;
    CHECK_EQ((*out)[0], PRIVATE_VOICE);
    CHECK_EQ(out->size(), GV_HEAD_LEN);
    CHECK_EQ((*out)[GV_BURST_TYPE_OFF], VOICE_HEAD);
    CHECK_EQ((*out)[17], 0x00);   // TS1 call_info
}

TEST(encode_private_head_ts2)
{
    CIpscVoice tr(MASTER_ID);
    auto dmrd = Tr(tr, Head(PRIVATE_VOICE, 2), 2, true);
    auto out = tr.Encode(*dmrd);
    CHECK(out.has_value());
    if (!out)
        return;
    CHECK_EQ((*out)[0], PRIVATE_VOICE);
    CHECK_EQ((*out)[17], TS_CALL_MSK);
}

TEST(encode_private_voice_slot_ts1)
{
    CIpscVoice tr(MASTER_ID);
    Tr(tr, Head(PRIVATE_VOICE, 1), 1, true);
    auto dmrd = Tr(tr, Slot(PRIVATE_VOICE, 1), 1, true);
    CHECK(dmrd.has_value());
    if (!dmrd)
        return;
    auto out = tr.Encode(*dmrd);
    CHECK(out.has_value());
    if (!out)
        return;
    CHECK_EQ((*out)[0], PRIVATE_VOICE);
    CHECK_EQ(out->size(), GV_VOICE_LEN);
    CHECK_EQ((*out)[GV_BURST_TYPE_OFF], SLOT1_VOICE);
}

TEST(encode_private_voice_slot_ts2)
{
    CIpscVoice tr(MASTER_ID);
    Tr(tr, Head(PRIVATE_VOICE, 2), 2, true);
    auto dmrd = Tr(tr, Slot(PRIVATE_VOICE, 2, true), 2, true);
    CHECK(dmrd.has_value());
    if (!dmrd)
        return;
    auto out = tr.Encode(*dmrd);
    CHECK(out.has_value());
    if (!out)
        return;
    CHECK_EQ((*out)[0], PRIVATE_VOICE);
    CHECK_EQ((*out)[GV_BURST_TYPE_OFF], SLOT2_VOICE);
}

TEST(group_encode_still_uses_0x80)
{
    CIpscVoice tr(MASTER_ID);
    auto dmrd = Tr(tr, Head(GROUP_VOICE, 2), 2, false);
    auto out = tr.Encode(*dmrd);
    CHECK(out.has_value());
    if (out)
        CHECK_EQ((*out)[0], GROUP_VOICE);
}

TEST(learn_private_peer_header)
{
    CIpscVoice tr(MASTER_ID);
    const Bytes sample = {0x81, 0x00, 0x01, 0xE2, 0x40, 0x14, 0x12, 0xD6, 0x87, 0x00, 0x23, 0x29,
                          0x01, 0x00, 0x00, 0x2E, 0x39, 0x20,
                          0x80, 0xDD, 0xC6, 0x18, 0x22, 0x6C, 0xC7, 0xF7, 0x00, 0x00, 0x00, 0x00, 0x01};
    tr.LearnPeerHeader(sample.data(), sample.size(), true);
    CHECK_EQ(CIpscVoiceProbe::PeerPrivateCallType(tr), 0x01);
}

// ---- test_ipsc_phase1.py ----

TEST(translator_reset)
{
    CIpscVoice tr(0);
    CIpscVoiceProbe::OutStreamId(tr, 1) = 0x01020304;
    tr.Reset();
    CHECK(!CIpscVoiceProbe::OutStreamId(tr, 1).has_value());
}

TEST(short_group_voice_returns_none)
{
    CIpscVoice tr(0);
    Bytes pkt(21, 0);
    pkt[0] = GROUP_VOICE;
    CHECK(!tr.Translate(pkt.data(), pkt.size(), 1, 0x0A, false, 0).has_value());
}

// ---- new tests ----

namespace
{
// a voice DMRD of the stream of PktGenHead (TS2) at superframe position pos, its AMBE bits from mark
SDmrd VoiceDmrd(int pos, uint8_t mark)
{
    SDmrd d = PktGenHead(SRC, DST, PEER, 1, false);
    d.frameType = pos == 0 ? 1 : 0;
    d.dtypeVseq = uint8_t(pos);
    d.payload.fill(mark);
    return d;
}
}   // namespace

// deviation from ipsc_voice.py (urfd e2e test_parrot, the echo plays back a little slower than real time):
// an empty slot waits up to one slot for its burst; a burst late by less than that keeps its slot, the
// cadence slips by the wait, and no silence goes out. RYSEN sends silence at once, and the late burst then
// blocks the queue until MAX_SYNTH_BURSTS ends the call.
TEST(pacer_waits_one_slot_for_a_late_burst)
{
    CIpscVoice tr(MASTER_ID);
    SSent sent;
    sent.Attach(tr);
    tr.HandleOutbound(PktGenHead(SRC, DST, PEER, 1, false), 0.0);
    tr.HandleOutbound(VoiceDmrd(0, 0x11), 0.0);
    tr.HandleOutbound(VoiceDmrd(1, 0x22), 0.0);
    tr.Poll(0.120 + 1e-6);                      // position 0
    tr.Poll(0.180 + 2e-6);                      // position 1
    tr.Poll(0.240 + 3e-6);                      // empty: it waits, nothing goes out
    CHECK_EQ(sent.pkts.size(), size_t(3));
    CHECK(Near(tr.NextDeadline(), 0.245 + 3e-6));
    tr.Poll(0.246);
    CHECK_EQ(sent.pkts.size(), size_t(3));
    tr.HandleOutbound(VoiceDmrd(2, 0x33), 0.270);   // 30 ms late: due at once
    CHECK(Near(tr.NextDeadline(), 0.270));
    tr.Poll(0.270);
    CHECK_EQ(sent.pkts.size(), size_t(4));
    // the next slot 60 ms after the late one
    CHECK(Near(tr.NextDeadline(), 0.330));
    tr.HandleOutbound(VoiceDmrd(3, 0x44), 0.300);
    tr.Poll(0.330);
    CHECK_EQ(sent.pkts.size(), size_t(5));
    const auto silence = SilenceIpsc();
    const size_t sizes[] = {52, 57, 57, 57};
    for (size_t i = 1; i < sent.pkts.size(); i++)
    {
        const Bytes &p = sent.pkts[i];
        CHECK_EQ(p[GV_BURST_TYPE_OFF], SLOT2_VOICE);
        CHECK_EQ(p.size(), sizes[i - 1]);
        CHECK(!std::equal(silence.begin(), silence.end(), p.begin() + 33));
    }
}

// deviation from ipsc_voice.py (urfd e2e, a 40 s call lost 15 bursts): polls that wake 2 ms after each due
// time keep the 60 ms cadence, so a real-time source never fills the backlog and no burst is lost
TEST(pacer_keeps_cadence_with_late_polls)
{
    CIpscVoice tr(MASTER_ID);
    SSent sent;
    sent.Attach(tr);
    tr.HandleOutbound(PktGenHead(SRC, DST, PEER, 1, false), 0.0);
    const int n = 600;   // 36 s
    int fed = 0;
    for (Clock t = 0.0; t < n * 0.060 + 1.0; t += 0.001)
    {
        while (fed < n && fed * 0.060 <= t + 1e-9)
        {
            tr.HandleOutbound(VoiceDmrd(fed % 6, uint8_t(fed)), fed * 0.060);
            fed++;
        }
        const Clock due = tr.NextDeadline();
        if (!std::isinf(due) && t >= due + 0.002 - 1e-9)
            tr.Poll(t);
    }
    // HEAD, the n bursts; then, as the source stops without a terminator, silence and the synthesized TERM
    CHECK(sent.pkts.size() > size_t(1 + n));
    const auto silence = SilenceIpsc();
    for (size_t i = 1; i <= size_t(n) && i < sent.pkts.size(); i++)
    {
        CHECK_EQ(sent.pkts[i][GV_BURST_TYPE_OFF], SLOT2_VOICE);
        CHECK(!std::equal(silence.begin(), silence.end(), sent.pkts[i].begin() + 33));
    }
}

namespace
{
// the voice header DMRD's terminator
SDmrd TermDmrd()
{
    SDmrd d = PktGenHead(SRC, DST, PEER, 1, false);
    d.dtypeVseq = 2;   // HBPF_SLT_VTERM
    d.payload = BptcBuildBurst(VoiceLc(DST, SRC), 2);
    return d;
}

struct STimed
{
    std::vector<std::pair<Clock, Bytes>> pkts;
    Clock now = 0.0;
    void Attach(CIpscVoice &tr) { tr.SetSend([this](const Bytes &b) { pkts.emplace_back(now, b); }); }
};

// a HEAD, then voice burst i (superframe position i % 6) at arrivals[i], a TERM at termAt (none if < 0);
// the poll wakes 1 ms after each deadline
STimed RunOutbound(const std::vector<Clock> &arrivals, Clock termAt, Clock until)
{
    CIpscVoice tr(MASTER_ID);
    STimed sent;
    sent.Attach(tr);
    tr.HandleOutbound(PktGenHead(SRC, DST, PEER, 1, false), arrivals[0]);
    size_t fed = 0;
    bool termed = termAt < 0;
    for (Clock t = arrivals[0]; t < until; t += 0.0005)
    {
        sent.now = t;
        while (fed < arrivals.size() && arrivals[fed] <= t + 1e-9)
        {
            tr.HandleOutbound(VoiceDmrd(int(fed % 6), uint8_t(fed)), t);
            fed++;
        }
        if (!termed && termAt <= t + 1e-9)
        {
            tr.HandleOutbound(TermDmrd(), t);
            termed = true;
        }
        const Clock due = tr.NextDeadline();
        if (!std::isinf(due) && t >= due + 0.001 - 1e-9)
            tr.Poll(t);
    }
    return sent;
}

struct SCallShape
{
    int heads = 0, terms = 0, voice = 0, silence = 0;
    bool oneSeq = true, positionsInOrder = true, termLast = false;
};

SCallShape Shape(const STimed &s)
{
    SCallShape c;
    const auto silence = SilenceIpsc();
    const size_t sizes[] = {52, 57, 57, 57, 66, 57};   // wire positions A..F
    int wirePos = 0;
    for (const auto &e : s.pkts)
    {
        const Bytes &p = e.second;
        if (p[5] != s.pkts.front().second[5])
            c.oneSeq = false;
        if (p[GV_BURST_TYPE_OFF] == VOICE_HEAD)
            c.heads++;
        else if (p[GV_BURST_TYPE_OFF] == VOICE_TERM)
            c.terms++;
        else
        {
            if (p.size() != sizes[wirePos])
                c.positionsInOrder = false;
            wirePos = (wirePos + 1) % 6;
            if (std::equal(silence.begin(), silence.end(), p.begin() + 33))
                c.silence++;
            else
                c.voice++;
        }
    }
    c.termLast = !s.pkts.empty() && s.pkts.back().second[GV_BURST_TYPE_OFF] == VOICE_TERM;
    return c;
}

// n bursts every period, from burst `from` on each `step` later
std::vector<Clock> SteppedSource(int n, Clock period, int from, Clock step)
{
    std::vector<Clock> a;
    for (int i = 0; i < n; i++)
        a.push_back(i * period + (i >= from ? step : 0.0));
    return a;
}

// one call, every burst, and no more silence slots than the jump spans plus one
void CheckOneCall(const std::vector<Clock> &arrivals, Clock step)
{
    const STimed s = RunOutbound(arrivals, arrivals.back() + 0.06, arrivals.back() + 1.0);
    const SCallShape c = Shape(s);
    CHECK_EQ(c.heads, 1);
    CHECK_EQ(c.terms, 1);
    CHECK(c.termLast);
    CHECK(c.oneSeq);
    CHECK(c.positionsInOrder);
    CHECK_EQ(c.voice, int(arrivals.size()));
    if (c.silence > int(step / SLOT_INTERVAL_S) + 1)
    {
        std::printf("  step %.3f s: %d silence slots\n", step, c.silence);
        CHECK(false);
    }
}
}   // namespace

// deviation from ipsc_voice.py (review of the urfd e2e round): the delay of the source jumps once; the call
// stays one call (one HEAD, one TERM, one call seq), every burst goes out, the wire positions run A..F on
// through the silence slots. RYSEN ends it after MAX_SYNTH_BURSTS silence slots and starts a new call.
TEST(pacer_keeps_the_call_when_the_source_delay_jumps)
{
    CheckOneCall(SteppedSource(100, 0.060, 10, 0.190), 0.190);
    for (const Clock step : {0.030, 0.090, 0.150, 0.170, 0.250, 0.500, 1.000, 1.500})
        CheckOneCall(SteppedSource(100, 0.060, 10, step), step);
}

TEST(pacer_keeps_the_call_when_a_slow_source_jumps)
{
    // a 61 ms source has drained the jitter buffer by burst 60
    CheckOneCall(SteppedSource(100, 0.061, 60, 0.130), 0.130);
    CheckOneCall(SteppedSource(100, 0.061, 60, 0.400), 0.400);
}

// the silence slots of a jump stay in the call; the burst after them goes out at once, the cadence counts
// from it
TEST(pacer_reanchors_on_the_late_burst)
{
    const auto arrivals = SteppedSource(30, 0.060, 10, 0.190);
    const STimed s = RunOutbound(arrivals, -1, 4.0);
    const SCallShape c = Shape(s);
    CHECK(c.silence >= 1);
    CHECK_EQ(c.voice, 30);
    // the late burst 10 goes out within 2 ms of its arrival, the next ones 60 ms apart
    const auto silence = SilenceIpsc();
    size_t i = 0;
    int voiceSeen = 0;
    for (; i < s.pkts.size(); i++)
    {
        const Bytes &p = s.pkts[i].second;
        if (p[GV_BURST_TYPE_OFF] == SLOT2_VOICE && !std::equal(silence.begin(), silence.end(), p.begin() + 33))
            if (++voiceSeen == 11)
                break;
    }
    CHECK(i < s.pkts.size());
    if (i + 2 < s.pkts.size())
    {
        CHECK(s.pkts[i].first - arrivals[10] < 0.002);
        CHECK(std::fabs(s.pkts[i + 1].first - s.pkts[i].first - 0.060) < 0.002);
    }
}

// deviation from ipsc_voice.py: after OUTBOUND_GAP_TIMEOUT_S (urfd's stream timeout) without any burst the
// call ends with a synthesized TERM, not after MAX_SYNTH_BURSTS silence slots
TEST(pacer_synthesizes_term_after_gap)
{
    const STimed s = RunOutbound({0.0, 0.0, 0.0}, -1, 3.0);
    const SCallShape c = Shape(s);
    CHECK_EQ(c.heads, 1);
    CHECK_EQ(c.voice, 3);
    CHECK_EQ(c.terms, 1);
    CHECK(c.termLast);
    CHECK(c.positionsInOrder);
    CHECK(c.silence > 20);
    const Clock termAt = s.pkts.back().first;
    CHECK(termAt >= OUTBOUND_GAP_TIMEOUT_S);
    CHECK(termAt < OUTBOUND_GAP_TIMEOUT_S + SLOT_INTERVAL_S + 0.002);
    CHECK_EQ(s.pkts.back().second.size(), GV_HEAD_LEN);
}

namespace
{
struct SLine { int ts; int burst; Bytes raw; };

std::vector<SLine> ReadIpscLines(const std::string &name)
{
    std::vector<SLine> out;
    std::ifstream f("tests/vectors/" + name);
    std::string line;
    while (std::getline(f, line))
    {
        std::istringstream s(line);
        SLine l;
        std::string hex;
        if (!(s >> l.ts >> l.burst >> hex))
            continue;
        for (size_t i = 0; i + 1 < hex.size(); i += 2)
            l.raw.push_back(uint8_t(std::stoi(hex.substr(i, 2), nullptr, 16)));
        out.push_back(l);
    }
    return out;
}

bool IsVoiceBurst(int bt) { return bt == SLOT1_VOICE || bt == SLOT2_VOICE; }
}   // namespace

TEST(vectors_lateentry_synclost)
{
    for (const char *name : {"lateentry_ipsc_in.txt", "synclost_ipsc_in.txt"})
    {
        const auto lines = ReadIpscLines(name);
        CHECK(lines.size() > 20);

        // the whole call as captured
        CIpscVoice tr(MASTER_ID);
        size_t voice = 0, dmrds = 0;
        for (const auto &l : lines)
        {
            auto d = tr.Translate(l.raw.data(), l.raw.size(), uint8_t(l.ts), uint8_t(l.burst), false, Get32(&l.raw[1]));
            if (IsVoiceBurst(l.burst) && l.raw.size() >= GV_VOICE_LEN)
            {
                voice++;
                CHECK(d.has_value());
            }
            if (d)
            {
                dmrds++;
                CHECK_EQ(int(d->slot), l.ts);
                CHECK_EQ(d->src, Get24(&l.raw[6]));
                CHECK_EQ(d->dst, Get24(&l.raw[9]));
            }
        }
        CHECK(voice > 15);
        CHECK(dmrds >= voice);

        // late entry: the headers are missed; the stream starts at the first burst E that carries the voice LC
        // (ipsc2hbp's rule: embedded LC flag 0x10 set, LC error flag 0x80 clear, FLCO of the LC repeat 0), and
        // from there on every voice burst yields a voice DMRD. In the synclost capture every burst E has the LC
        // error flag set, so that call is never entered late.
        CIpscVoice late(MASTER_ID);
        bool started = false;
        size_t lateVoice = 0;
        for (const auto &l : lines)
        {
            if (l.burst == VOICE_HEAD)
                continue;
            auto d = late.Translate(l.raw.data(), l.raw.size(), uint8_t(l.ts), uint8_t(l.burst), false, Get32(&l.raw[1]));
            if (!IsVoiceBurst(l.burst) || l.raw.size() < GV_VOICE_LEN)
                continue;
            if (!started && l.raw.size() > 56 && (l.raw[32] & 0x10) && !(l.raw[32] & 0x80) && l.raw[56] == 0x00)
                started = true;
            CHECK_EQ(d.has_value(), started);
            if (d)
            {
                lateVoice++;
                CHECK_EQ(int(d->slot), l.ts);
                CHECK(d->frameType == 0 || d->frameType == 1);
            }
        }
        if (std::string(name) == "lateentry_ipsc_in.txt")
            CHECK(lateVoice > 5);
        else
            CHECK_EQ(lateVoice, size_t(0));
    }
}

// ---- embedded LC pass-through (deviation from ipsc_voice.py) ----

namespace
{
// a GPS Info LC (FLCO 8) as a radio sends it in its embedded signalling
const std::array<uint8_t, 9> GPS_LC = {0x08, 0x00, 0x00, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC};

// one superframe A..F as a Motorola repeater sends it, with frags in bursts B..E
std::vector<Bytes> Superframe(const std::array<std::array<uint8_t, 4>, 4> *frags)
{
    std::vector<Bytes> out;
    for (int pos = 0; pos < 6; pos++)
    {
        const size_t len = pos == 0 ? 52 : pos == 4 ? 66 : 57;
        Bytes p = MakePacket(GROUP_VOICE, 1, SLOT1_VOICE, len);
        p[31] = pos == 0 ? 0x14 : pos == 4 ? 0x22 : 0x19;
        p[32] = pos == 0 ? 0x40 : pos == 4 ? 0x16 : 0x06;
        for (int i = 0; i < 19; i++)
            p[33 + i] = uint8_t(0x11 * (i + 1));
        if (pos >= 1 && pos <= 4 && frags)
            std::copy((*frags)[pos - 1].begin(), (*frags)[pos - 1].end(), p.begin() + 52);
        if (pos == 4)
        {
            const auto lc = VoiceLc(DST, SRC);
            std::copy(lc.begin(), lc.end(), p.begin() + 56);
            p[65] = 0x14;
        }
        if (pos == 5)
            p[56] = 0x10;
        out.push_back(p);
    }
    return out;
}

std::array<std::array<uint8_t, 4>, 4> InboundFragments(CIpscVoice &tr, const std::vector<Bytes> &sf)
{
    std::array<std::array<uint8_t, 4>, 4> got{};
    for (int pos = 0; pos < 6; pos++)
    {
        auto d = Tr(tr, sf[pos], 1);
        CHECK(d.has_value());
        if (d && pos >= 1 && pos <= 4)
            got[pos - 1] = EmbFragment(d->payload);
    }
    return got;
}
}   // namespace

TEST(inbound_keeps_repeater_embedded_lc)
{
    const auto frags = EmbeddedLcFragments(GPS_LC);
    CIpscVoice tr(MASTER_ID);
    CHECK(Tr(tr, Head(GROUP_VOICE, 1), 1).has_value());
    const auto got = InboundFragments(tr, Superframe(&frags));
    CHECK(got == frags);
    CHECK_EQ(EmbeddedLcDecode(got), GPS_LC);
}

TEST(inbound_rebuilds_null_embedded_lc_from_voice_lc)
{
    CIpscVoice tr(MASTER_ID);
    CHECK(Tr(tr, Head(GROUP_VOICE, 1), 1).has_value());
    const auto got = InboundFragments(tr, Superframe(nullptr));
    CHECK_EQ(EmbeddedLcDecode(got), VoiceLc(DST, SRC));
}

TEST(inbound_voice_burst_layout)
{
    // the AMBE goes through 49 -> 72 bit, the EMB around the LC bits is that of burst B (colour code 1)
    const auto frags = EmbeddedLcFragments(GPS_LC);
    const auto sf = Superframe(&frags);
    CIpscVoice tr(MASTER_ID);
    Tr(tr, Head(GROUP_VOICE, 1), 1);
    auto a = Tr(tr, sf[0], 1);
    auto b = Tr(tr, sf[1], 1);
    CHECK(a && b);
    if (!a || !b)
        return;
    CHECK_EQ(int(a->frameType), 1);
    CHECK_EQ(int(b->frameType), 0);
    CHECK_EQ(int(b->dtypeVseq), 1);
    // BS_VOICE_SYNC in burst A, EMB B (0x13 .. 0x91) around the fragment of burst B
    const uint8_t sync[6] = {0x75, 0x5F, 0xD7, 0xDF, 0x75, 0xF7};
    for (int i = 0; i < 48; i++)
    {
        const bool want = sync[i / 8] & (0x80 >> (i % 8));
        const bool have = a->payload[(108 + i) / 8] & (0x80 >> ((108 + i) % 8));
        CHECK_EQ(have, want);
    }
    auto bitsAt = [&](int from) {
        uint8_t v = 0;
        for (int i = 0; i < 8; i++)
            if (b->payload[(from + i) / 8] & (0x80 >> ((from + i) % 8)))
                v |= uint8_t(0x80 >> i);
        return v;
    };
    CHECK_EQ(bitsAt(108), 0x13);
    CHECK_EQ(bitsAt(148), 0x91);
    // AMBE back to the IPSC field
    std::array<std::array<uint8_t, 9>, 3> a72;
    ExtractAmbe72(b->payload.data(), a72);
    std::array<uint8_t, 19> ipsc{};
    JoinIpscAmbe({Ambe72To49(a72[0]), Ambe72To49(a72[1]), Ambe72To49(a72[2])}, ipsc.data());
    std::array<std::array<uint8_t, 7>, 3> want49, have49;
    SplitIpscAmbe(&sf[1][33], want49);
    SplitIpscAmbe(ipsc.data(), have49);
    CHECK(want49 == have49);
}

TEST(outbound_carries_dmrd_embedded_lc)
{
    // urfd's DMRD carries a GPS LC (or its talker alias) in bursts B..E; it reaches the repeater unchanged,
    // unless the repeater opted out of the alias, then the voice LC goes out as in RYSEN
    const auto frags = EmbeddedLcFragments(GPS_LC);
    for (bool alias : {true, false})
    {
        CIpscVoice tr(MASTER_ID);
        tr.SetSendAlias(alias);
        SSent sent;
        sent.Attach(tr);
        SDmrd head = PktGenHead(SRC, DST, PEER, 0, false);
        tr.HandleOutbound(head, 0.0);
        for (int pos = 0; pos < 6; pos++)
        {
            SDmrd v = head;
            v.frameType = pos == 0 ? 1 : 0;
            v.dtypeVseq = uint8_t(pos);
            if (pos >= 1 && pos <= 4)
                SetEmbFragment(v.payload, frags[pos - 1]);
            tr.HandleOutbound(v, 0.0);
        }
        for (int k = 1; k <= 8; k++)
            tr.Poll(k * SLOT_INTERVAL_S + 1e-9);
        CHECK(sent.pkts.size() >= 7);
        if (sent.pkts.size() < 7)
            continue;
        const auto voiceFrags = EmbeddedLcFragments(VoiceLc(DST, SRC));
        for (int pos = 1; pos <= 4; pos++)
        {
            const Bytes &p = sent.pkts[1 + pos];
            CHECK(p.size() >= 56);
            std::array<uint8_t, 4> f{};
            std::copy(p.begin() + 52, p.begin() + 56, f.begin());
            CHECK(f == (alias ? frags[pos - 1] : voiceFrags[pos - 1]));
        }
    }
}

// ---- call boundary, identity and late entry as ipsc2hbp translator.py (deviation from ipsc_voice.py) ----

namespace
{
const uint32_t ALIAS_SRC = 0x414243;   // alias bytes in the header of a talker alias superframe
const uint32_t ALIAS_DST = 0x444546;

struct SPkt
{
    uint8_t callSeq = 0x42;
    uint32_t rtp = 1000;
    bool priv = false;
    uint32_t src = SRC, dst = DST;
    int ctrl = -1;     // control byte override
    int flco = -1;     // FLCO of the LC repeat in burst E
    const std::array<std::array<uint8_t, 4>, 4> *frags = nullptr;   // nullptr: voice LC fragments
    bool nullFrag[4] = {false, false, false, false};
};

void Stamp(Bytes &p, const SPkt &o)
{
    p[0] = o.priv ? PRIVATE_VOICE : GROUP_VOICE;
    p[5] = o.callSeq;
    Put24(&p[6], o.src);
    Put24(&p[9], o.dst);
    Put32(&p[22], o.rtp);
}

Bytes HeadPkt(const SPkt &o) { Bytes p = MakePacket(GROUP_VOICE, 1, VOICE_HEAD, 54); Stamp(p, o); return p; }
Bytes TermPkt(const SPkt &o) { Bytes p = MakePacket(GROUP_VOICE, 1, VOICE_TERM, 54); Stamp(p, o); return p; }

// one TS1 voice burst at superframe position pos, as a Motorola repeater sends it
Bytes VoicePkt(int pos, const SPkt &o)
{
    const size_t len = pos == 0 ? 52 : pos == 4 ? 66 : 57;
    Bytes p = MakePacket(GROUP_VOICE, 1, SLOT1_VOICE, len);
    Stamp(p, o);
    p[31] = pos == 0 ? 0x14 : pos == 4 ? 0x22 : 0x19;
    p[32] = pos == 0 ? 0x40 : pos == 4 ? 0x16 : 0x06;
    if (o.ctrl >= 0)
        p[32] = uint8_t(o.ctrl);
    for (int i = 0; i < 19; i++)
        p[33 + i] = uint8_t(0x11 * (i + 1) + pos);
    const auto lc = VoiceLc(DST, SRC);
    auto voiceFrags = EmbeddedLcFragments(lc);
    const auto &frags = o.frags ? *o.frags : voiceFrags;
    if (pos >= 1 && pos <= 4 && !o.nullFrag[pos - 1])
        std::copy(frags[pos - 1].begin(), frags[pos - 1].end(), p.begin() + 52);
    if (pos >= 1 && pos <= 3)
        p[56] = uint8_t(pos == 1 ? 0x12 : 0x16);
    if (pos == 4)
    {
        std::copy(lc.begin(), lc.end(), p.begin() + 56);
        p[56] = uint8_t(o.flco >= 0 ? o.flco : (o.priv ? 0x03 : 0x00));
        p[65] = 0x14;
    }
    if (pos == 5)
        p[56] = 0x10;
    return p;
}

std::optional<SDmrd> In(CIpscVoice &tr, const Bytes &p, bool priv = false)
{
    return tr.Translate(p.data(), p.size(), 1, p[GV_BURST_TYPE_OFF], priv, Get32(&p[1]));
}
}   // namespace

TEST(callseq_churn_with_continuous_rtp_keeps_one_stream)
{
    CIpscVoice tr(MASTER_ID);
    SPkt o;
    o.callSeq = 0x10;
    auto head = In(tr, HeadPkt(o));
    CHECK(head.has_value());
    if (!head)
        return;
    for (int sf = 0; sf < 3; sf++)
    {
        o.callSeq = uint8_t(0x10 + sf);   // XPR8400 with talker alias: a new call seq every superframe
        for (int pos = 0; pos < 6; pos++)
        {
            o.rtp += 480;
            auto d = In(tr, VoicePkt(pos, o));
            CHECK(d.has_value());
            if (d)
            {
                CHECK_EQ(d->streamId, head->streamId);
                CHECK_EQ(int(d->dtypeVseq), pos);
            }
        }
    }
    o.callSeq = 0x77;
    o.rtp += 480;
    auto term = In(tr, TermPkt(o));
    CHECK(term.has_value());
    if (term)
    {
        CHECK_EQ(int(term->frameType), 2);
        CHECK_EQ(int(term->dtypeVseq), 2);
        CHECK_EQ(term->streamId, head->streamId);
    }
    o.rtp += 480;
    CHECK(!In(tr, VoicePkt(1, o)).has_value());   // the stream is closed
}

TEST(ta_superframe_header_leaves_dmrd_identity)
{
    CIpscVoice tr(MASTER_ID);
    SPkt o;
    CHECK(In(tr, HeadPkt(o)).has_value());
    for (int sf = 0; sf < 2; sf++)
        for (int pos = 0; pos < 6; pos++)
        {
            SPkt b = o;
            b.rtp = o.rtp += 480;
            if (sf == 1)
            {
                b.src = ALIAS_SRC;
                b.dst = ALIAS_DST;
                b.callSeq = 0x99;
                b.flco = 0x04;
            }
            auto d = In(tr, VoicePkt(pos, b));
            CHECK(d.has_value());
            if (d)
            {
                CHECK_EQ(d->src, SRC);
                CHECK_EQ(d->dst, DST);
            }
        }
    o.rtp += 480;
    SPkt t = o;
    t.src = ALIAS_SRC;
    t.dst = ALIAS_DST;
    auto term = In(tr, TermPkt(t));
    CHECK(term.has_value());
    if (term)
    {
        CHECK_EQ(term->src, SRC);
        CHECK_EQ(term->dst, DST);
        std::array<uint8_t, 9> lc;
        CHECK(BptcDecodeLc(term->payload.data(), lc));
        CHECK_EQ(lc, VoiceLc(DST, SRC));
    }
}

TEST(rtp_jump_in_voice_ends_stream_until_valid_burst_e)
{
    CIpscVoice tr(MASTER_ID);
    SPkt o;
    auto head = In(tr, HeadPkt(o));
    CHECK(head.has_value());
    o.rtp += 480;
    CHECK(In(tr, VoicePkt(0, o)).has_value());
    o.rtp += 8000;   // the largest jump that still continues the call
    auto b = In(tr, VoicePkt(1, o));
    CHECK(b.has_value());
    if (b && head)
        CHECK_EQ(b->streamId, head->streamId);

    o.rtp += 8001;   // a new call
    CHECK(!In(tr, VoicePkt(2, o)).has_value());
    o.rtp += 480;
    CHECK(!In(tr, VoicePkt(3, o)).has_value());
    SPkt bad = o;
    bad.rtp = o.rtp += 480;
    bad.ctrl = 0x96;   // burst E with a corrupt LC
    CHECK(!In(tr, VoicePkt(4, bad)).has_value());
    for (int pos : {5, 0, 1, 2, 3})
    {
        o.rtp += 480;
        CHECK(!In(tr, VoicePkt(pos, o)).has_value());
    }
    o.rtp += 480;
    auto e = In(tr, VoicePkt(4, o));
    CHECK(e.has_value());
    if (e && head)
    {
        CHECK(e->streamId != head->streamId);
        CHECK_EQ(int(e->dtypeVseq), 4);
    }
}

TEST(late_entry_deferred_on_lc_error_and_foreign_flco)
{
    CIpscVoice tr(MASTER_ID);
    SPkt o;
    o.ctrl = 0x96;
    CHECK(!In(tr, VoicePkt(4, o)).has_value());
    o.ctrl = 0x16;
    o.flco = 0x04;   // talker alias header in burst E
    o.rtp += 480 * 6;
    CHECK(!In(tr, VoicePkt(4, o)).has_value());
    o.ctrl = 0x17;   // voice frame 1 bad, LC good
    o.flco = -1;
    o.rtp += 480 * 6;
    auto d = In(tr, VoicePkt(4, o));
    CHECK(d.has_value());
    if (d)
    {
        CHECK_EQ(int(d->dtypeVseq), 4);
        CHECK_EQ(d->src, SRC);
        CHECK_EQ(d->dst, DST);
    }
}

// ipsc2hbp tests/test_rf_features.py test_late_entry_skips_corrupt_burst_e_lc
TEST(late_entry_skips_corrupt_burst_e_lc)
{
    const auto lines = ReadIpscLines("lateentry_ipsc_in.txt");
    CHECK(lines.size() > 40);
    if (lines.size() <= 40)
        return;
    auto forged = lines;
    forged[8].raw[56] = 0x00;   // packet 8's corrupt LC with a group FLCO: only the LC error bit rejects it
    struct SCase { size_t join; size_t anchor; const std::vector<SLine> *lines; };
    for (const SCase &c : {SCase{4, 14, &lines}, SCase{33, 38, &lines}, SCase{4, 14, &forged}})
    {
        CIpscVoice tr(MASTER_ID);
        std::optional<size_t> anchor;
        for (size_t idx = 0; idx < c.lines->size(); idx++)
        {
            const auto &l = (*c.lines)[idx];
            if (idx < c.join || l.burst == 1 || (l.burst & 0x7F) == 0x13)
                continue;
            auto d = tr.Translate(l.raw.data(), l.raw.size(), uint8_t(l.ts), uint8_t(l.burst), false, Get32(&l.raw[1]));
            if (d && !anchor)
                anchor = idx;
            if (d)
            {
                CHECK_EQ(d->src, Get24(&lines[14].raw[6]));
                CHECK_EQ(d->dst, Get24(&lines[14].raw[9]));
            }
        }
        CHECK(anchor == std::optional<size_t>(c.anchor));
    }
}

// byte 17 bit 7, privacy (dmrgo v2.0.8 transport/ipsc CallInfo): what urfd tells an encrypted private call by, the
// service options of the header's LC and, on late entry, the PI bit of the EMB
TEST(encrypted_private_call_shows_in_header_and_emb)
{
    for (bool priv : {true, false})
        for (bool privacy : {true, false})
        {
            CIpscVoice tr(MASTER_ID);
            SPkt o;
            o.priv = priv;
            Bytes head = HeadPkt(o);
            Bytes burst = VoicePkt(4, o);
            for (Bytes *p : {&head, &burst})
                (*p)[17] = uint8_t(((*p)[17] & 0x7F) | (privacy ? 0x80 : 0x00));
            CIpscVoice late(MASTER_ID);
            const auto h = In(tr, head, priv), b = In(late, burst, priv);
            CHECK(h && b);
            if (!h || !b)
                return;
            std::array<uint8_t, 9> lc{};
            CHECK(BptcDecodeLc(h->payload.data(), lc));
            CHECK_EQ(int(lc[2] & 0x40), priv && privacy ? 0x40 : 0x00);
            CHECK_EQ(bool(Qr1676Decode(BurstEmb(b->payload.data())).data & 0x04), priv && privacy);
        }
}

TEST(private_call_full_and_late_entry)
{
    const auto lines = ReadIpscLines("pvt_ipsc_in.txt");
    CHECK(lines.size() > 20);
    for (bool late : {false, true})
    {
        CIpscVoice tr(MASTER_ID);
        std::optional<size_t> first;
        size_t n = 0;
        bool sawTerm = false;
        for (size_t idx = 0; idx < lines.size(); idx++)
        {
            const auto &l = lines[idx];
            if (late && l.burst == VOICE_HEAD)
                continue;
            auto d = tr.Translate(l.raw.data(), l.raw.size(), uint8_t(l.ts), uint8_t(l.burst), true, Get32(&l.raw[1]));
            if (!d)
                continue;
            n++;
            if (!first)
                first = idx;
            CHECK(d->unit);
            CHECK(BuildDmrd(*d)[15] & HBPF_UNIT_CALL);
            CHECK_EQ(d->src, Get24(&l.raw[6]));
            CHECK_EQ(d->dst, Get24(&l.raw[9]));
            if (d->frameType == 2)
            {
                std::array<uint8_t, 9> lc;
                CHECK(BptcDecodeLc(d->payload.data(), lc));
                CHECK_EQ(int(lc[0]), 0x03);   // unit to unit voice LC, as the unit flag
                if (d->dtypeVseq == 2)
                    sawTerm = true;
            }
        }
        CHECK(sawTerm);
        CHECK(n > 20);
        if (late)
        {
            // the first burst E with the private FLCO in its LC repeat
            CHECK(first.has_value());
            if (first)
            {
                const auto &l = lines[*first];
                CHECK(l.raw.size() > 56 && (l.raw[32] & 0x10) && l.raw[56] == 0x03);
            }
        }
        else
            CHECK(first == std::optional<size_t>(0));
    }
}

TEST(synclost_second_call_gets_new_stream)
{
    const auto lines = ReadIpscLines("synclost_ipsc_in.txt");
    CHECK(lines.size() > 23);
    if (lines.size() <= 23)
        return;
    CIpscVoice tr(MASTER_ID);
    std::optional<uint32_t> first, second;
    for (size_t idx = 0; idx < lines.size(); idx++)
    {
        const auto &l = lines[idx];
        auto d = tr.Translate(l.raw.data(), l.raw.size(), uint8_t(l.ts), uint8_t(l.burst), false, Get32(&l.raw[1]));
        if (!d)
            continue;
        // packet 22 is a HEAD with the same call seq after an RTP jump, without a TERM in between
        auto &id = idx < 22 ? first : second;
        if (!id)
            id = d->streamId;
        CHECK_EQ(d->streamId, *id);
    }
    CHECK(first && second);
    CHECK(first != second);
}

// ipsc2hbp tests/test_rf_features.py test_burst_a_resyncs_superframe
TEST(burst_a_resyncs_superframe)
{
    CIpscVoice tr(MASTER_ID);
    int seen = 0, expectPos = -1;
    for (const auto &l : ReadIpscLines("synclost_ipsc_in.txt"))
    {
        if ((l.burst & 0x7F) == 0x13)
            continue;   // dropped by the IPSC protocol layer
        auto d = tr.Translate(l.raw.data(), l.raw.size(), uint8_t(l.ts), uint8_t(l.burst), false, Get32(&l.raw[1]));
        CHECK(d.has_value());
        if (!d || l.burst == VOICE_HEAD || l.burst == VOICE_TERM)
            continue;
        const bool wantSync = l.raw[32] & 0x40;
        if (wantSync)
        {
            seen++;
            CHECK_EQ(int(d->frameType), 1);
            expectPos = 1;
        }
        else if (expectPos > 0)
        {
            CHECK_EQ(int(d->frameType), 0);
            CHECK_EQ(int(d->dtypeVseq), expectPos);
            expectPos++;
        }
    }
    CHECK_EQ(seen, 7);
}

TEST(resync_on_burst_a_after_lost_bursts)
{
    const auto frags = EmbeddedLcFragments(GPS_LC);
    CIpscVoice tr(MASTER_ID);
    SPkt o;
    o.frags = &frags;
    CHECK(In(tr, HeadPkt(o)).has_value());
    for (int pos : {0, 1, 2, 0, 1})   // bursts D, E, F lost
    {
        o.rtp += 480;
        auto d = In(tr, VoicePkt(pos, o));
        CHECK(d.has_value());
        if (!d)
            continue;
        CHECK_EQ(int(d->frameType), pos == 0 ? 1 : 0);
        CHECK_EQ(int(d->dtypeVseq), pos);
        if (pos == 1)
        {
            // the fragment of burst B sits between the EMB of burst B
            CHECK(EmbFragment(d->payload) == frags[0]);
            uint8_t first = 0, last = 0;
            for (int i = 0; i < 8; i++)
            {
                if (d->payload[(108 + i) / 8] & (0x80 >> ((108 + i) % 8)))
                    first |= uint8_t(0x80 >> i);
                if (d->payload[(148 + i) / 8] & (0x80 >> ((148 + i) % 8)))
                    last |= uint8_t(0x80 >> i);
            }
            CHECK_EQ(first, 0x13);
            CHECK_EQ(last, 0x91);
        }
    }
}

TEST(embedded_lc_fallback_per_superframe)
{
    const auto gps = EmbeddedLcFragments(GPS_LC);
    const auto voice = EmbeddedLcFragments(VoiceLc(DST, SRC));

    // inbound: B from the repeater decides for the superframe, a null C stays null;
    // a null B takes the voice LC for all four
    {
        CIpscVoice tr(MASTER_ID);
        SPkt o;
        o.frags = &gps;
        CHECK(In(tr, HeadPkt(o)).has_value());
        for (int sf = 0; sf < 2; sf++)
        {
            SPkt b = o;
            b.nullFrag[sf == 0 ? 1 : 0] = true;
            std::array<std::array<uint8_t, 4>, 4> got{};
            for (int pos = 0; pos < 6; pos++)
            {
                b.rtp = o.rtp += 480;
                auto d = In(tr, VoicePkt(pos, b));
                CHECK(d.has_value());
                if (d && pos >= 1 && pos <= 4)
                    got[pos - 1] = EmbFragment(d->payload);
            }
            if (sf == 0)
            {
                CHECK(got[0] == gps[0]);
                CHECK((got[1] == std::array<uint8_t, 4>{}));
                CHECK(got[2] == gps[2]);
                CHECK(got[3] == gps[3]);
            }
            else
                CHECK(got == voice);
        }
    }

    // outbound: the same rule on the DMRD's fragments
    {
        CIpscVoice tr(MASTER_ID);
        SSent sent;
        sent.Attach(tr);
        SDmrd head = PktGenHead(SRC, DST, PEER, 0, false);
        tr.HandleOutbound(head, 0.0);
        for (int sf = 0; sf < 2; sf++)
            for (int pos = 0; pos < 6; pos++)
            {
                SDmrd v = head;
                v.frameType = pos == 0 ? 1 : 0;
                v.dtypeVseq = uint8_t(pos);
                const bool isNull = (sf == 0 && pos == 2) || (sf == 1 && pos == 1);
                if (pos >= 1 && pos <= 4)
                    SetEmbFragment(v.payload, isNull ? std::array<uint8_t, 4>{} : gps[pos - 1]);
                tr.HandleOutbound(v, 0.0);
            }
        for (int k = 1; k <= 14; k++)
            tr.Poll(k * SLOT_INTERVAL_S + 1e-9);
        CHECK(sent.pkts.size() >= 13);
        if (sent.pkts.size() < 13)
            return;
        for (int sf = 0; sf < 2; sf++)
            for (int pos = 1; pos <= 4; pos++)
            {
                const Bytes &p = sent.pkts[1 + sf * 6 + pos];
                std::array<uint8_t, 4> f{};
                std::copy(p.begin() + 52, p.begin() + 56, f.begin());
                std::array<uint8_t, 4> want = sf == 1 ? voice[pos - 1] : pos == 2 ? std::array<uint8_t, 4>{} : gps[pos - 1];
                CHECK(f == want);
            }
    }
}

// ---- colour code (deviation from ipsc_voice.py and ipsc2hbp translator.py: both send colour code 1) ----

namespace
{
// what Translate reports as the colour code of each line of a capture (nullopt: none)
std::vector<std::optional<uint8_t>> CaptureColourCodes(const std::string &name)
{
    std::vector<std::optional<uint8_t>> out;
    CIpscVoice tr(MASTER_ID);
    for (const auto &l : ReadIpscLines(name))
    {
        std::optional<uint8_t> cc;
        tr.Translate(l.raw.data(), l.raw.size(), uint8_t(l.ts), uint8_t(l.burst), false, Get32(&l.raw[1]), &cc);
        out.push_back(cc);
    }
    return out;
}

// the IPSC EMB byte of a burst B..F: colour code, PI, LCSS, shifted left by one (the QR parity left out)
uint8_t IpscEmbByte(uint8_t cc, uint8_t lcss, bool pi = false) { return uint8_t(cc << 4 | (pi ? 8 : 0) | lcss << 1); }

// the offset of the EMB byte of an IPSC voice burst B..F: right after the length byte's count
size_t EmbOffset(const Bytes &p) { return 31 + p[31]; }

// the lateentry capture's header and first superframe A..F (lines 0, 4..9), on colour code cc
std::vector<Bytes> CaptureCall(uint8_t cc)
{
    const auto lines = ReadIpscLines("lateentry_ipsc_in.txt");
    const uint8_t lcss[] = {1, 3, 3, 2, 0};
    std::vector<Bytes> out{lines[0].raw};
    out[0][51] = uint8_t(cc << 4 | 1);
    for (int pos = 0; pos < 6; pos++)
    {
        Bytes p = lines[size_t(4 + pos)].raw;
        if (pos > 0)
            p[EmbOffset(p)] = IpscEmbByte(cc, lcss[pos - 1]);
        out.push_back(p);
    }
    return out;
}

std::optional<uint8_t> TrCc(CIpscVoice &tr, const Bytes &p)
{
    std::optional<uint8_t> cc;
    tr.Translate(p.data(), p.size(), 1, p[GV_BURST_TYPE_OFF], false, Get32(&p[1]), &cc);
    return cc;
}
}   // namespace

// where the colour code is on the IPSC wire: the byte after the RS parity of VOICE_HEAD / VOICE_TERM is the slot
// type (colour code << 4 | data type 1 or 2), and the last byte of bursts B..F is the EMB without its parity
// (colour code << 4 | PI << 3 | LCSS << 1). The repeater has decoded both; IPSC carries no FEC for them
TEST(ipsc_inbound_colour_code_from_captures)
{
    // the ipsc2hbp captures are on colour code 1
    for (const char *name : {"lateentry_ipsc_in.txt", "pvt_ipsc_in.txt"})
    {
        const auto ccs = CaptureColourCodes(name);
        size_t clean = 0;
        for (const auto &cc : ccs)
            if (cc)
            {
                clean++;
                CHECK_EQ(*cc, 1);
            }
        CHECK(clean > 20);
        CHECK(ccs[0] == uint8_t(1));   // the header
    }
    CHECK(CaptureColourCodes("pvt_ipsc_in.txt").back() == uint8_t(1));   // the terminator

    // the synclost capture loses sync: its damaged EMBs mostly fail the LCSS of their position; one of them
    // (line 20, burst D, 0x06) passes as colour code 0, between clean fields on colour code 1
    const auto lost = CaptureColourCodes("synclost_ipsc_in.txt");
    size_t other = 0;
    for (size_t i = 0; i < lost.size(); i++)
        if (lost[i] && *lost[i] != 1)
        {
            other++;
            CHECK(i == 0 || !lost[i - 1] || *lost[i - 1] == 1);
        }
    CHECK(other <= 1);

    // zeroed headers, terminators and bursts teach nothing
    for (const auto &cc : CaptureColourCodes("parity_in.txt"))
        CHECK(!cc);
}

TEST(ipsc_inbound_colour_code_clean_fields_only)
{
    const auto call = CaptureCall(5);
    {
        CIpscVoice tr(MASTER_ID);
        CHECK(TrCc(tr, call[0]) == uint8_t(5));    // header
        CHECK(!TrCc(tr, call[1]));                // burst A has no EMB
        for (size_t i = 2; i < call.size(); i++)
            CHECK(TrCc(tr, call[i]) == uint8_t(5));
    }
    auto expectNone = [&](Bytes damaged, size_t at) {
        CIpscVoice tr(MASTER_ID);
        for (size_t i = 0; i < at; i++)
            TrCc(tr, call[i]);
        CHECK(!TrCc(tr, damaged));
    };
    Bytes h = call[0];
    h[40] ^= 0x04;                               // an LC bit: the RS(12,9) check fails
    expectNone(h, 0);
    h = call[0];
    h[51] = 0x52;                                // the data type of a terminator on a header
    expectNone(h, 0);
    h = call[0];
    h[51] = 0x00;
    expectNone(h, 0);
    Bytes b = call[2];                           // burst B
    b[EmbOffset(b)] = IpscEmbByte(5, 3);         // the LCSS of burst C
    expectNone(b, 2);
    b[EmbOffset(b)] = uint8_t(IpscEmbByte(5, 1) | 1);
    expectNone(b, 2);
    b[EmbOffset(b)] = IpscEmbByte(5, 1, true);   // PI
    expectNone(b, 2);
    b[EmbOffset(b)] = 0x00;
    expectNone(b, 2);
    Bytes f = call[6];                           // burst F: colour code 0 with LCSS 0 and PI 0 is all zero
    f[EmbOffset(f)] = 0x00;
    expectNone(f, 6);
    // a burst without a stream has no position
    CIpscVoice tr(MASTER_ID);
    CHECK(!TrCc(tr, call[2]));
    // colour code 0 is learnable from the header and bursts B..E
    const auto zero = CaptureCall(0);
    CIpscVoice z(MASTER_ID);
    CHECK(TrCc(z, zero[0]) == uint8_t(0));
    TrCc(z, zero[1]);
    CHECK(TrCc(z, zero[2]) == uint8_t(0));
}

TEST(ipsc_inbound_dmrd_unchanged_by_colour_code)
{
    // the DMRD towards urfd is built as before (colour code 1), whatever the repeater's
    const auto a = CaptureCall(1), b = CaptureCall(9);
    CIpscVoice ta(MASTER_ID), tb(MASTER_ID);
    for (size_t i = 0; i < a.size(); i++)
    {
        auto da = Tr(ta, a[i], 1), db = Tr(tb, b[i], 1);
        CHECK(da && db);
        if (da && db)
            CHECK_EQ(da->payload, db->payload);
    }
}

namespace
{
// a whole outbound call through Encode on colour code cc: HEAD, the bursts A..F of mark-filled DMRDs, TERM
std::vector<Bytes> EncodeCall(uint8_t cc)
{
    CIpscVoice tr(MASTER_ID);
    tr.SetColourCode(cc);
    std::vector<Bytes> out;
    auto add = [&](const SDmrd &d) {
        auto p = tr.Encode(d);
        CHECK(p.has_value());
        if (p)
            out.push_back(*p);
    };
    add(PktGenHead(SRC, DST, PEER, 1, false));
    for (int pos = 0; pos < 6; pos++)
    {
        SDmrd v = VoiceDmrd(pos, uint8_t(0x21 + pos));
        v.payload = BptcBuildBurst(VoiceLc(DST, SRC), 1);   // AMBE bits of some content, not silence
        v.payload[pos] ^= 0x5A;
        add(v);
    }
    add(TermDmrd());
    return out;
}

// the offset of the colour code byte of an outbound packet, 0 for burst A
size_t CcOffset(const Bytes &p)
{
    if (p[GV_BURST_TYPE_OFF] == VOICE_HEAD || p[GV_BURST_TYPE_OFF] == VOICE_TERM)
        return 51;
    return p[31] == 0x14 ? 0 : EmbOffset(p);
}
}   // namespace

TEST(ipsc_outbound_colour_code_rewrite)
{
    const auto ref = EncodeCall(1);
    CHECK_EQ(ref.size(), size_t(8));
    // colour code 1 is the bytes as before: 0x11 / 0x12 and the EMB bytes of the CC-1 table
    CHECK_EQ(ref[0][51], 0x11);
    CHECK_EQ(ref[7][51], 0x12);
    const uint8_t cc1[] = {0x12, 0x16, 0x16, 0x14, 0x10};
    for (int pos = 1; pos < 6; pos++)
        CHECK_EQ(ref[size_t(1 + pos)][CcOffset(ref[size_t(1 + pos)])], cc1[pos - 1]);
    const uint8_t lcss[] = {1, 3, 3, 2, 0};
    for (unsigned cc = 0; cc < 16; cc++)
    {
        const auto got = EncodeCall(uint8_t(cc));
        CHECK_EQ(got.size(), ref.size());
        if (got.size() != ref.size())
            continue;
        for (size_t i = 0; i < got.size(); i++)
        {
            CHECK_EQ(got[i].size(), ref[i].size());
            if (got[i].size() != ref[i].size())
                continue;
            const size_t at = CcOffset(got[i]);
            for (size_t k = 0; k < got[i].size(); k++)
                if (k != at || at == 0)
                    CHECK_EQ(got[i][k], ref[i][k]);   // AMBE, LC, embedded LC, headers: byte-identical
        }
        CHECK_EQ(got[0][51], uint8_t(cc << 4 | 1));
        CHECK_EQ(got[7][51], uint8_t(cc << 4 | 2));
        for (int pos = 1; pos < 6; pos++)
        {
            const Bytes &p = got[size_t(1 + pos)];
            CHECK_EQ(p[CcOffset(p)], IpscEmbByte(uint8_t(cc), lcss[pos - 1]));
            CHECK_EQ(p[CcOffset(p)], uint8_t(EmbBytes(uint8_t(cc), false, lcss[pos - 1])[0] & 0xFE));
        }
    }
}

TEST(ipsc_outbound_colour_code_pinned_per_stream)
{
    CIpscVoice tr(MASTER_ID);
    SSent sent;
    sent.Attach(tr);
    tr.SetColourCode(2);
    CHECK_EQ(tr.ColourCode(), 2);
    tr.HandleOutbound(PktGenHead(SRC, DST, PEER, 1, false), 0.0);
    tr.SetColourCode(5);   // learned mid-call: the open stream keeps its colour code
    for (int pos = 0; pos < 6; pos++)
        tr.HandleOutbound(VoiceDmrd(pos, uint8_t(0x30 + pos)), 0.060 * pos);
    tr.HandleOutbound(TermDmrd(), 0.36);
    for (Clock t = 0.0; t < 2.0; t += 0.005)
        tr.Poll(t);
    CHECK_EQ(sent.pkts.size(), size_t(8));
    for (const auto &p : sent.pkts)
        if (CcOffset(p))
            CHECK_EQ(p[CcOffset(p)] >> 4, 2);
    CHECK_EQ(sent.pkts.back()[GV_BURST_TYPE_OFF], VOICE_TERM);

    // the next stream opens on the colour code in use now
    sent.pkts.clear();
    SDmrd head = PktGenHead(SRC, DST, PEER, 1, false);
    head.streamId = 0x0BADF00D;
    tr.HandleOutbound(head, 3.0);
    CHECK_EQ(sent.pkts.size(), size_t(1));
    if (!sent.pkts.empty())
        CHECK_EQ(sent.pkts[0][51], 0x51);

    // a stream without a voice header pins at its first burst; its synthesized terminator keeps it
    CIpscVoice h(MASTER_ID);
    SSent hs;
    hs.Attach(h);
    h.SetColourCode(7);
    h.HandleOutbound(VoiceDmrd(0, 0x40), 0.0);
    h.HandleOutbound(VoiceDmrd(1, 0x41), 0.06);
    h.SetColourCode(8);
    for (Clock t = 0.0; t < 4.0; t += 0.005)
        h.Poll(t);
    CHECK(hs.pkts.size() >= 3);
    if (!hs.pkts.empty())
        CHECK_EQ(hs.pkts.back()[GV_BURST_TYPE_OFF], VOICE_TERM);
    for (const auto &p : hs.pkts)
        if (CcOffset(p))
            CHECK_EQ(p[CcOffset(p)] >> 4, 7);
}

TEST(ipsc_encode_pins_a_headerless_stream)
{
    CIpscVoice tr(MASTER_ID);
    tr.SetColourCode(7);
    auto a = tr.Encode(VoiceDmrd(0, 0x40));
    tr.SetColourCode(8);
    auto b = tr.Encode(VoiceDmrd(1, 0x41));
    auto t = tr.Encode(TermDmrd());
    CHECK(a && b && t);
    if (!a || !b || !t)
        return;
    CHECK_EQ((*b)[CcOffset(*b)] >> 4, 7);
    CHECK_EQ((*t)[51], 0x72);
    // the next stream without a header opens on the colour code in use now
    auto c = tr.Encode(VoiceDmrd(1, 0x42));
    CHECK(c.has_value());
    if (c)
        CHECK_EQ((*c)[CcOffset(*c)] >> 4, 8);
}
