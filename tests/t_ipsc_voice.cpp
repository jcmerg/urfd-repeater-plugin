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

TEST(paced_deadline_does_not_accumulate_callback_cost)
{
    CHECK(Near(PacedNextDeadline(1.000, 1.005), 1.065));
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

TEST(pacer_synthesizes_term_after_gap)
{
    CIpscVoice tr(MASTER_ID);
    SSent sent;
    sent.Attach(tr);
    tr.HandleOutbound(*Tr(tr, Head(), 2), 0.0);
    for (int i = 0; i < 3; i++)
        tr.HandleOutbound(*Tr(tr, Slot(), 2), 0.0);
    CHECK_EQ(sent.pkts.size(), size_t(1));

    for (int k = 1; k <= 40; k++)
        tr.Poll(k * SLOT_INTERVAL_S + 1e-9);

    // HEAD, 3 voice, MAX_SYNTH_BURSTS - 1 silence slots, the TERM in place of the last silence slot
    CHECK_EQ(sent.pkts.size(), size_t(1 + 3 + (MAX_SYNTH_BURSTS - 1) + 1));
    const auto silence = SilenceIpsc();
    const size_t sizes[] = {57, 66, 57, 52, 57};   // positions 3, 4, 5, 0, 1
    for (int i = 0; i < MAX_SYNTH_BURSTS - 1 && 4 + i < int(sent.pkts.size()); i++)
    {
        const Bytes &p = sent.pkts[4 + i];
        CHECK_EQ(p[GV_BURST_TYPE_OFF], SLOT2_VOICE);
        CHECK_EQ(p.size(), sizes[i]);
        CHECK(std::equal(silence.begin(), silence.end(), p.begin() + 33));
    }
    int terms = 0;
    for (const auto &p : sent.pkts)
        if (p[GV_BURST_TYPE_OFF] == VOICE_TERM)
            terms++;
    CHECK_EQ(terms, 1);
    CHECK_EQ(sent.pkts.back().size(), GV_HEAD_LEN);
    CHECK_EQ(sent.pkts.back()[GV_BURST_TYPE_OFF], VOICE_TERM);
    CHECK(std::isinf(tr.NextDeadline()));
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

        // late entry: the headers are missed; the stream starts at the first burst E whose control byte is
        // exactly 0x16 (RYSEN's rule), and from there on every voice burst yields a voice DMRD. In the synclost
        // capture every burst E has the LC error bit (0x80) set, so RYSEN never enters that call late.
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
            if (!started && l.raw[32] == 0x16)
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
