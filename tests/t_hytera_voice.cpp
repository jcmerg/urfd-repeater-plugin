// Hytera voice translator: media <-> DMRD, call boundary, late entry, synthesized terminator
//
// Ports of RYSEN tests/test_hytera_inbound.py (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
//
// Not ported: the four midstream_join_* tests (urfd has no late-join signal), and the SMS/data tests
// pd685g_hsms_34_block_is_translated_not_dumped, private_sms_hello_maps_csbk_header_and_blocks,
// second_sms_from_same_radios_gets_a_new_stream, private_sms_long_grows_data_blocks and
// sms_round_trip_keeps_captured_slot_types (SMS and data are a non-goal). voice_without_header_is_dropped
// becomes voice_without_header_opens_late_entry_stream; the group-only gate of encode_group is not ported.
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "core/AmbeConv.h"
#include "core/Bptc.h"
#include "core/ColourCode.h"
#include "core/Dmrd.h"
#include "hytera/HyteraConst.h"
#include "hytera/HyteraVoice.h"
#include "tests/check.h"
#include "tests/hex.h"
#include "tests/hytera_media_fixture.h"

using namespace RPT_NS;

namespace
{

constexpr uint32_t TEST_STREAM = 0x01020304;
constexpr uint32_t PEER_ID = 123456;

CHyteraVoice Inbound()
{
    return CHyteraVoice(PEER_ID, [] { return TEST_STREAM; });
}

// a stream factory that hands out 1, 2, 3, ... so that a new stream shows as a new id
CHyteraVoice CountingInbound()
{
    auto next = std::make_shared<uint32_t>(0);
    return CHyteraVoice(PEER_ID, [next] { return ++*next; });
}

CHyteraVoice::STranslated Tr(CHyteraVoice &v, const Bytes &b)
{
    return v.Translate(b.data(), b.size());
}

uint8_t Flags(const SDmrd &d)
{
    return BuildDmrd(d)[15];
}

Bytes Slice(const Bytes &b, size_t from, size_t to)
{
    return Bytes(b.begin() + from, b.begin() + to);
}

Bytes WireId(uint32_t id)
{
    const uint32_t v = id << 8;
    return Bytes{uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
}

Bytes ToBytes(const std::array<uint8_t, 33> &a)
{
    return Bytes(a.begin(), a.end());
}

// the synthetic Payload() (bytes 0..32, no valid slot type or EMB) as Encode sends it on colour code 1: the slot
// type of a header or terminator (dataType 1, 2) or the EMB of a voice burst B..F (dataType 0, with the LCSS of its
// position for an EMB beyond correction) encoded again
std::array<uint8_t, 33> AsSent(std::array<uint8_t, 33> p, uint8_t dataType, uint8_t lcss = 0)
{
    if (dataType)
        SetBurstSlotType(p.data(), 1, dataType);
    else
        RecolourVoiceBurst(p.data(), 1, lcss);
    return p;
}

} // namespace

// ---- inbound ----

TEST(hytera_captured_ts1_header_to_dmrd)
{
    auto v = Inbound();
    auto r = Tr(v, FromHex(TS1_HEADER));
    CHECK(r.dmrd.has_value());
    CHECK(r.drop == CHyteraVoice::EDrop::NONE);
    // value from the capture TS1_FIXTURES['header'], RYSEN tests/test_hytera_inbound.py (4af599c)
    CHECK_EQ(r.dmrd->src, 2348831u);
    // value from the capture TS1_FIXTURES['header'], RYSEN tests/test_hytera_inbound.py (4af599c)
    CHECK_EQ(r.dmrd->dst, 235u);
    CHECK_EQ(r.dmrd->rptr, PEER_ID);
    CHECK_EQ(Flags(*r.dmrd), 0x21);
    CHECK_EQ(r.dmrd->streamId, TEST_STREAM);
    // value from the capture TS1_FIXTURES['header'], RYSEN tests/test_hytera_inbound.py (4af599c)
    CHECK_EQ(ToBytes(r.dmrd->payload),
             FromHex("030109b8051835286780b2c1446dff57d75df5de321004883e80942043c18c035b"));
    CHECK_EQ(r.dmrd->ber, 0);
}

TEST(hytera_captured_voice_cycle_and_terminator_flags)
{
    auto v = Inbound();
    CHECK(Tr(v, FromHex(TS1_HEADER)).dmrd.has_value());
    const struct { const char *hex; uint8_t flags; } before[] = {{TS1_C, 0x10}, {TS1_D, 0x01}, {TS1_E, 0x02}, {TS1_F, 0x03}};
    for (const auto &c : before)
    {
        auto r = Tr(v, FromHex(c.hex));
        CHECK(r.dmrd.has_value());
        if (r.dmrd)
            CHECK_EQ(Flags(*r.dmrd), c.flags);
    }
    auto sync = Tr(v, FromHex(TS1_HYTERA_SYNC));
    CHECK(!sync.dmrd);
    CHECK(sync.drop == CHyteraVoice::EDrop::CONTROL);
    const struct { const char *hex; uint8_t flags; } after[] = {{TS1_A, 0x04}, {TS1_B, 0x05}, {TS1_TERM, 0x22}};
    for (const auto &c : after)
    {
        auto r = Tr(v, FromHex(c.hex));
        CHECK(r.dmrd.has_value());
        if (r.dmrd)
            CHECK_EQ(Flags(*r.dmrd), c.flags);
    }
    // the terminator closed the stream: a second one has none
    auto again = Tr(v, WithSeq(TS1_TERM, 0x26));
    CHECK(!again.dmrd);
    CHECK(again.drop == CHyteraVoice::EDrop::NO_STREAM);
}

TEST(hytera_captured_ts2_header_sets_slot_flag)
{
    auto v = Inbound();
    auto r = Tr(v, FromHex(TS2_HEADER));
    CHECK(r.dmrd.has_value());
    CHECK_EQ(Flags(*r.dmrd), 0xa1);
    // value from the capture TS2_HEADER, RYSEN tests/test_hytera_inbound.py (4af599c)
    CHECK_EQ(r.dmrd->dst, 2350u);
}

TEST(hytera_duplicate_wire_sequence_is_dropped)
{
    auto v = Inbound();
    const Bytes p = FromHex(TS1_HEADER);
    CHECK(Tr(v, p).dmrd.has_value());
    auto r = Tr(v, p);
    CHECK(!r.dmrd);
    CHECK(r.drop == CHyteraVoice::EDrop::DUPLICATE);
}

TEST(hytera_private_call_sets_unit_flag)
{
    auto v = Inbound();
    Bytes p = FromHex(TS1_HEADER);
    p[MEDIA_CALL_TYPE_OFFSET] = CALL_PRIVATE;
    auto r = Tr(v, p);
    CHECK(r.dmrd.has_value());
    CHECK_EQ(Flags(*r.dmrd), 0x61);
}

TEST(hytera_unknown_length_is_gated)
{
    auto v = Inbound();
    const Bytes p(103, 0);   // RYSEN's unknown length
    auto r = Tr(v, p);
    CHECK(!r.dmrd);
    CHECK(r.drop == CHyteraVoice::EDrop::BAD_LENGTH);
}

TEST(hytera_unknown_call_type_and_slot_are_dropped)
{
    auto v = Inbound();
    Bytes call = FromHex(TS1_HEADER);
    call[MEDIA_CALL_TYPE_OFFSET] = 0x07;
    CHECK(Tr(v, call).drop == CHyteraVoice::EDrop::UNKNOWN_CALL_TYPE);
    Bytes ts = FromHex(TS1_HEADER);
    ts[MEDIA_TIMESLOT_OFFSET] = 0x33;
    CHECK(Tr(v, ts).drop == CHyteraVoice::EDrop::UNKNOWN_SLOT);
    Bytes slot = FromHex(TS1_HEADER);
    slot[MEDIA_SLOT_TYPE_OFFSET] = 0x12;
    CHECK(Tr(v, slot).drop == CHyteraVoice::EDrop::UNKNOWN_SLOT);
    Bytes wake = FromHex(TS1_HEADER);
    wake[MEDIA_SLOT_TYPE_OFFSET] = 0xdd;
    wake[MEDIA_SLOT_TYPE_OFFSET + 1] = 0xdd;
    CHECK(Tr(v, wake).drop == CHyteraVoice::EDrop::CONTROL);
    // none of them touched the slot: the header still opens the stream
    CHECK(Tr(v, FromHex(TS1_HEADER)).dmrd.has_value());
}

TEST(hytera_zero_stream_id_is_refused)
{
    CHyteraVoice v(PEER_ID, [] { return 0u; });
    auto r = Tr(v, FromHex(TS1_HEADER));
    CHECK(!r.dmrd);
    CHECK(r.drop == CHyteraVoice::EDrop::NO_STREAM_ID);
}

TEST(hytera_payload_conversion_requires_exact_length)
{
    const Bytes short33(33, 0);
    CHECK(!HyteraPayloadToDmrd(short33.data(), short33.size()));
    Bytes seq(34);
    for (size_t i = 0; i < seq.size(); i++)
        seq[i] = uint8_t(i);
    auto c = HyteraPayloadToDmrd(seq.data(), seq.size());
    CHECK(c.has_value());
    CHECK_EQ(Bytes(c->begin(), c->begin() + 6), (Bytes{0x01, 0x00, 0x03, 0x02, 0x05, 0x04}));
}

TEST(hytera_oracle_uplink_rssi_stays_zero)
{
    auto v = Inbound();
    const Bytes p = FromHex(TS1_HEADER);
    auto r = Tr(v, p);
    // value from the capture TS1_FIXTURES['header'], RYSEN tests/test_hytera_inbound.py (4af599c)
    CHECK_EQ(HyteraUplinkRssi(p.data(), p.size()), 0);
    CHECK_EQ(r.dmrd->ber, 0);
    CHECK_EQ(r.dmrd->rssi, 0);
}

TEST(hytera_non_zero_uplink_quality_byte_is_dmrd_rssi)
{
    auto v = Inbound();
    CHECK(Tr(v, FromHex(TS1_HEADER)).dmrd.has_value());
    Bytes voice = FromHex(TS1_C);
    voice[MEDIA_PAYLOAD_OFFSET + 32] = 87;
    auto r = Tr(v, voice);
    CHECK(r.dmrd.has_value());
    CHECK_EQ(r.dmrd->ber, 0);
    CHECK_EQ(r.dmrd->rssi, 87);
}

TEST(hytera_voice_without_header_opens_late_entry_stream)
{
    auto v = Inbound();
    auto r = Tr(v, FromHex(TS1_C));
    CHECK(r.dmrd.has_value());
    CHECK_EQ(Flags(*r.dmrd), 0x10);
    CHECK_EQ(r.dmrd->streamId, TEST_STREAM);
}

TEST(hytera_repeated_header_keeps_stream)
{
    auto v = CountingInbound();
    auto a = Tr(v, FromHex(TS1_HEADER));
    auto b = Tr(v, WithSeq(TS1_HEADER, 0x1d));
    CHECK(a.dmrd && b.dmrd);
    CHECK_EQ(a.dmrd->streamId, b.dmrd->streamId);
}

TEST(hytera_second_over_of_same_radio_is_new_stream)
{
    auto v = CountingInbound();
    auto h1 = Tr(v, FromHex(TS1_HEADER));
    auto c = Tr(v, FromHex(TS1_C));
    auto h2 = Tr(v, WithSeq(TS1_HEADER, 0x1c + 5));
    CHECK(h1.dmrd && c.dmrd && h2.dmrd);
    CHECK_EQ(h1.dmrd->streamId, c.dmrd->streamId);
    CHECK(h2.dmrd->streamId != h1.dmrd->streamId);
}

TEST(hytera_wire_seq_jump_starts_new_stream)
{
    auto v = CountingInbound();
    auto h = Tr(v, FromHex(TS1_HEADER));
    auto c = Tr(v, FromHex(TS1_C));
    auto d = Tr(v, WithSeq(TS1_D, 0x1f + 60));
    CHECK(h.dmrd && c.dmrd && d.dmrd);
    CHECK_EQ(h.dmrd->streamId, c.dmrd->streamId);
    CHECK(d.dmrd->streamId != c.dmrd->streamId);
}

TEST(hytera_older_wire_seq_starts_new_stream)
{
    // a packet one older than the last shows as a step of 255
    auto v = CountingInbound();
    auto h = Tr(v, FromHex(TS1_HEADER));
    auto c = Tr(v, FromHex(TS1_C));
    auto d = Tr(v, WithSeq(TS1_D, 0x1f - 1));
    CHECK(h.dmrd && c.dmrd && d.dmrd);
    CHECK(d.dmrd->streamId != c.dmrd->streamId);
}

TEST(hytera_wire_seq_wrap_continues)
{
    auto v = CountingInbound();
    auto h = Tr(v, WithSeq(TS1_HEADER, 0xfe));
    auto c = Tr(v, WithSeq(TS1_C, 0xff));
    auto d = Tr(v, WithSeq(TS1_D, 0x00));
    CHECK(h.dmrd && c.dmrd && d.dmrd);
    CHECK_EQ(c.dmrd->streamId, h.dmrd->streamId);
    CHECK_EQ(d.dmrd->streamId, h.dmrd->streamId);
}

TEST(hytera_data_slots_give_no_dmrd)
{
    auto v = Inbound();
    for (const char *f : {"sms_private_hello_ts1.hex", "sms_private_long_ts1.hex", "sms_private_pd685g_34_ts2.hex"})
    {
        const auto lines = ReadHexLines(std::string("tests/vectors/hytera/") + f);
        CHECK(!lines.empty());
        for (const auto &p : lines)
        {
            auto r = Tr(v, p);
            CHECK(!r.dmrd);
            CHECK(r.drop == CHyteraVoice::EDrop::DATA);
        }
    }
    CHECK(Tr(v, FromHex(TS1_HEADER)).dmrd.has_value());
}

TEST(hytera_dmrd_seq_is_one_running_counter)
{
    auto v = Inbound();
    auto a = Tr(v, FromHex(TS1_HEADER));
    auto b = Tr(v, FromHex(TS2_HEADER));
    auto c = Tr(v, FromHex(TS1_C));
    CHECK(a.dmrd && b.dmrd && c.dmrd);
    CHECK_EQ(a.dmrd->seq, 0);
    CHECK_EQ(b.dmrd->seq, 1);
    CHECK_EQ(c.dmrd->seq, 2);
}

// ---- outbound ----

TEST(hytera_header_carries_voice_lc_to_rd985)
{
    CHyteraVoice v(PEER_ID);
    auto e = v.Encode(Dmrd(0xa1, 0x10203040, 1234567, 9002));
    CHECK(e.has_value());
    CHECK_EQ(e->ts, 2);
    CHECK(!e->paced);
    CHECK_EQ(e->packet.size(), MEDIA_MIN_LEN);
    CHECK_EQ(Slice(e->packet, 0, 26), FromHex("00000000000000000100050102000000" "22221111111100001000"));
    const auto sent = AsSent(Payload(), 1);
    // an independent oracle: dmr_utils3 const.py SLOT_TYPE['VOICE_LC_HEAD'] of colour code 1
    const auto out = *HyteraPayloadToDmrd(e->packet.data() + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN);
    CHECK_EQ(BurstSlotType(out.data()), 0x11B8Cu);
    auto wire = DmrdPayloadToHytera(sent.data(), sent.size());
    CHECK_EQ(Slice(e->packet, 26, 60), Bytes(wire->begin(), wire->end()));
    CHECK_EQ(Slice(e->packet, 63, 67), WireId(9002));
}

TEST(hytera_voice_and_terminator_use_outbound_packet_types)
{
    CHyteraVoice v(PEER_ID);
    CHECK(v.Encode(Dmrd(0x21)).has_value());
    auto voice = v.Encode(Dmrd(0x02));
    CHECK(voice.has_value());
    CHECK_EQ(voice->ts, 1);
    CHECK(voice->paced);
    const Bytes &p = voice->packet;
    CHECK_EQ(p[4], 1);
    CHECK_EQ(p[8], 0x01);
    CHECK_EQ(Slice(p, 0, 4), FromHex("5a5a5a5a"));
    CHECK_EQ(Slice(p, 18, 20), FromHex("9999"));
    CHECK_EQ(Slice(p, 20, 26), FromHex("111100001000"));
    auto back = HyteraPayloadToDmrd(p.data() + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN);
    CHECK(back && *back == AsSent(Payload(), 0, 3));   // burst C

    auto term = v.Encode(Dmrd(0x22));
    CHECK(term.has_value());
    CHECK(term->paced);
    const Bytes &t = term->packet;
    CHECK_EQ(t[4], 2);
    CHECK_EQ(t[8], 0x03);
    CHECK_EQ(Slice(t, 0, 4), FromHex("5a5a5a5a"));
    CHECK_EQ(Slice(t, 18, 20), FromHex("2222"));
    CHECK_EQ(Slice(t, 20, 26), Bytes(6, 0));
    CHECK(!v.OutStreamOpen(1));
}

TEST(hytera_ts2_header_layout)
{
    CHyteraVoice v(PEER_ID);
    auto e = v.Encode(Dmrd(0xa1, 0x10203040, 1234567, 9002));
    CHECK(e.has_value());
    CHECK_EQ(e->ts, 2);
    CHECK_EQ(e->packet[8], 0x01);
    CHECK_EQ(e->packet[12], 2);
    CHECK_EQ(Slice(e->packet, 16, 18), FromHex("2222"));
    CHECK_EQ(Slice(e->packet, 63, 67), WireId(9002));
}

TEST(hytera_private_call_uses_captured_private_marker)
{
    CHyteraVoice v(PEER_ID);
    auto h = v.Encode(Dmrd(0xe1, 0x12345678, 9990, 1234567));
    CHECK(h.has_value());
    CHECK_EQ(h->ts, 2);
    CHECK(!h->paced);
    CHECK_EQ(h->packet[MEDIA_CALL_TYPE_OFFSET], 0x00);
    CHECK_EQ(Slice(h->packet, 63, 67), WireId(1234567));
    CHECK_EQ(Slice(h->packet, 67, 71), WireId(9990));
    auto voice = v.Encode(Dmrd(0xc2, 0x12345678, 9990, 1234567));
    CHECK(voice.has_value());
    CHECK(voice->paced);
    CHECK_EQ(voice->packet[MEDIA_CALL_TYPE_OFFSET], 0x00);
}

TEST(hytera_voice_cycle_uses_captured_envelope_prefixes)
{
    CHyteraVoice v(PEER_ID);
    auto h = v.Encode(Dmrd(0x21));
    CHECK_EQ(Slice(h->packet, 0, 4), Bytes(4, 0));
    CHECK_EQ(Slice(h->packet, 18, 20), FromHex("1111"));
    auto sync = v.Encode(Dmrd(0x10));
    CHECK_EQ(Slice(sync->packet, 0, 4), FromHex("5a5a5a5a"));
    CHECK_EQ(Slice(sync->packet, 18, 20), FromHex("7777"));
    auto e = v.Encode(Dmrd(0x04));
    CHECK_EQ(Slice(e->packet, 0, 4), FromHex("eeee1111"));
    CHECK_EQ(Slice(e->packet, 18, 20), FromHex("bbbb"));
    auto ongoing = v.Encode(Dmrd(0x02));
    CHECK(ongoing->paced);
    CHECK_EQ(Slice(ongoing->packet, 0, 4), FromHex("5a5a5a5a"));
    CHECK_EQ(Slice(ongoing->packet, 18, 20), FromHex("9999"));
}

TEST(hytera_outbound_burst_phase_matches_ipsc2_downlink)
{
    CHyteraVoice v(PEER_ID);
    const uint32_t stream = 0x50607080;
    v.Encode(Dmrd(0x21, stream));
    const struct { uint8_t flags; const char *slot; const char *prefix; } expected[] = {
        {0x10, "7777", "5a5a5a5a"}, {0x01, "8888", "5a5a5a5a"}, {0x02, "9999", "5a5a5a5a"},
        {0x03, "aaaa", "5a5a5a5a"}, {0x04, "bbbb", "eeee1111"}, {0x05, "cccc", "5a5a5a5a"},
    };
    for (const auto &x : expected)
    {
        auto e = v.Encode(Dmrd(x.flags, stream));
        CHECK(e.has_value());
        if (!e)
            continue;
        CHECK_EQ(Slice(e->packet, 18, 20), FromHex(x.slot));
        CHECK_EQ(Slice(e->packet, 0, 4), FromHex(x.prefix));
    }
}

TEST(hytera_headerless_and_replaced_streams_get_call_start)
{
    CHyteraVoice v(PEER_ID);
    auto first = v.Encode(Dmrd(0x02, 0x01010101, 1234567, 9001));
    CHECK(first.has_value());
    CHECK(!first->paced);
    CHECK_EQ(first->packet[8], 0x02);
    CHECK_EQ(Slice(first->packet, 0, 4), FromHex("5a5a5a5a"));
    CHECK_EQ(Slice(first->packet, 18, 20), FromHex("eeee"));
    CHECK_EQ(Slice(first->packet, 22, 26), FromHex("11110000"));
    // dst 9001 (00 23 29) and src 1234567 (12 d6 87), each byte followed by 00
    CHECK_EQ(Slice(first->packet, 26, 44), FromHex("000000000000" "000023002900" "1200d6008700"));

    auto voice = v.Encode(Dmrd(0x03, 0x01010101));
    CHECK(voice.has_value());
    CHECK(voice->paced);
    CHECK_EQ(voice->packet[8], 0x01);
    CHECK_EQ(Slice(voice->packet, 0, 4), FromHex("5a5a5a5a"));

    auto replacement = v.Encode(Dmrd(0x04, 0x02020202));
    CHECK(replacement.has_value());
    CHECK(!replacement->paced);
    CHECK_EQ(replacement->packet[4], 0);
    CHECK_EQ(replacement->packet[8], 0x02);
}

TEST(hytera_unknown_voice_subtype_cannot_replace_active_stream)
{
    CHyteraVoice v(PEER_ID);
    CHECK(!v.Encode(Dmrd(0x1f, 0x09090909)));
    auto valid = v.Encode(Dmrd(0x10, 0x01010101));
    CHECK(valid.has_value());
    CHECK_EQ(Slice(valid->packet, 18, 20), FromHex("eeee"));
}

TEST(hytera_payload_round_trip_and_quality_byte)
{
    auto wire = DmrdPayloadToHytera(Payload().data(), Payload().size(), 0x58);
    CHECK(wire.has_value());
    CHECK_EQ((*wire)[32], 0x58);
    auto back = HyteraPayloadToDmrd(wire->data(), wire->size());
    CHECK(back && *back == Payload());
    const Bytes short32(32, 0);
    CHECK(!DmrdPayloadToHytera(short32.data(), short32.size()));
}

TEST(hytera_synthesize_term_after_voice)
{
    CHyteraVoice v(PEER_ID);
    CHECK(v.Encode(Dmrd(0x21)).has_value());
    CHECK(v.Encode(Dmrd(0x10)).has_value());
    CHECK(v.Encode(Dmrd(0x01)).has_value());
    CHECK(v.OutStreamOpen(1));
    auto t = v.SynthesizeTerm(1);
    CHECK(t.has_value());
    CHECK_EQ(t->ts, 1);
    CHECK(t->paced);
    CHECK_EQ(t->packet[8], 0x03);
    CHECK_EQ(Slice(t->packet, 18, 20), FromHex("2222"));
    CHECK_EQ(Slice(t->packet, 20, 26), Bytes(6, 0));
    CHECK_EQ(t->packet[MEDIA_CALL_TYPE_OFFSET], CALL_GROUP);
    auto burst = HyteraPayloadToDmrd(t->packet.data() + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN);
    CHECK(burst.has_value());
    std::array<uint8_t, 9> lc{};
    CHECK(BptcDecodeLc(burst->data(), lc));
    // FLCO group, then dst 9001 and src 1234567
    CHECK_EQ(Bytes(lc.begin(), lc.end()), FromHex("000000002329" "12d687"));
    CHECK(!v.OutStreamOpen(1));
    CHECK(!v.SynthesizeTerm(1));
}

TEST(hytera_synthesize_term_private_call)
{
    CHyteraVoice v(PEER_ID);
    CHECK(v.Encode(Dmrd(0xe1, 0x12345678, 9990, 1234567)).has_value());
    auto t = v.SynthesizeTerm(2);
    CHECK(t.has_value());
    CHECK_EQ(t->packet[MEDIA_CALL_TYPE_OFFSET], CALL_PRIVATE);
    auto burst = HyteraPayloadToDmrd(t->packet.data() + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN);
    std::array<uint8_t, 9> lc{};
    CHECK(BptcDecodeLc(burst->data(), lc));
    // FLCO private, dst 1234567, src 9990
    CHECK_EQ(Bytes(lc.begin(), lc.end()), FromHex("03000012d687" "002706"));
    CHECK(!v.SynthesizeTerm(1));
}

TEST(hytera_data_dmrd_not_encoded)
{
    CHyteraVoice v(PEER_ID);
    CHECK(!v.Encode(Dmrd(0x63)));
    CHECK(!v.OutStreamOpen(1));
}

TEST(hytera_reset_clears_both_directions)
{
    auto v = Inbound();
    CHECK(Tr(v, FromHex(TS1_HEADER)).dmrd.has_value());
    CHECK(v.Encode(Dmrd(0x21)).has_value());
    v.Reset();
    CHECK(!v.OutStreamOpen(1));
    // the same wire seq is no duplicate after a reset, and the DMRD seq starts again at 0
    auto r = Tr(v, FromHex(TS1_HEADER));
    CHECK(r.dmrd.has_value());
    CHECK_EQ(r.dmrd->seq, 0);
}

TEST(hytera_set_peer_id_is_dmrd_rptr)
{
    auto v = Inbound();
    v.SetPeerId(123457);
    auto r = Tr(v, FromHex(TS1_HEADER));
    CHECK(r.dmrd.has_value());
    CHECK_EQ(r.dmrd->rptr, 123457u);
}

namespace
{
// a DMRD voice burst whose embedded LC bits (116..147) are all zero, the EMB left as it is
SDmrd WithoutEmbeddedLc(SDmrd d)
{
    for (int i = 116; i < 148; i++)
        d.payload[i / 8] &= uint8_t(~(0x80 >> (i % 8)));
    return d;
}

// the 32 embedded LC bits and the 16 EMB bits of an outbound media packet's burst
std::array<uint8_t, 4> SentFragment(const Bytes &packet)
{
    auto b = *HyteraPayloadToDmrd(packet.data() + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN);
    std::array<uint8_t, 4> f{};
    for (int i = 0; i < 32; i++)
        if ((b[(116 + i) / 8] >> (7 - (116 + i) % 8)) & 1)
            f[i / 8] |= uint8_t(0x80 >> (i % 8));
    return f;
}

Bytes SentEmb(const Bytes &packet)
{
    auto b = *HyteraPayloadToDmrd(packet.data() + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN);
    Bytes e(2, 0);
    for (int i = 0; i < 8; i++)
    {
        if ((b[(108 + i) / 8] >> (7 - (108 + i) % 8)) & 1)
            e[0] |= uint8_t(0x80 >> i);
        if ((b[(148 + i) / 8] >> (7 - (148 + i) % 8)) & 1)
            e[1] |= uint8_t(0x80 >> i);
    }
    return e;
}
} // namespace

TEST(hytera_superframe_without_embedded_lc_gets_voice_lc)
{
    CHyteraVoice v(PEER_ID);
    const uint32_t stream = 0x0a0b0c0d;
    CHECK(v.Encode(Dmrd(0x21, stream, 1234567, 9002)).has_value());
    CHECK(v.Encode(WithoutEmbeddedLc(Dmrd(0x10, stream, 1234567, 9002))).has_value());
    const auto want = EmbeddedLcFragments({0x00, 0x00, 0x00, 0x00, 0x23, 0x2a, 0x12, 0xd6, 0x87});
    const char *emb[4] = {"1391", "1774", "1774", "1507"};
    std::array<std::array<uint8_t, 4>, 4> got{};
    for (uint8_t pos = 1; pos <= 4; pos++)
    {
        auto e = v.Encode(WithoutEmbeddedLc(Dmrd(pos, stream, 1234567, 9002)));
        CHECK(e.has_value());
        if (!e)
            continue;
        got[pos - 1] = SentFragment(e->packet);
        CHECK_EQ(Bytes(got[pos - 1].begin(), got[pos - 1].end()), Bytes(want[pos - 1].begin(), want[pos - 1].end()));
        CHECK_EQ(SentEmb(e->packet), FromHex(emb[pos - 1]));
        // the AMBE bits stay
        auto b = *HyteraPayloadToDmrd(e->packet.data() + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN);
        CHECK_EQ(Bytes(b.begin(), b.begin() + 13), Bytes(Payload().begin(), Payload().begin() + 13));
        CHECK_EQ(Bytes(b.begin() + 20, b.end()), Bytes(Payload().begin() + 20, Payload().end()));
    }
    const auto lc = EmbeddedLcDecode(got);
    CHECK_EQ(Bytes(lc.begin(), lc.end()), FromHex("00000000232a12d687"));
}

TEST(hytera_superframe_with_embedded_lc_is_unchanged)
{
    CHyteraVoice v(PEER_ID);
    const uint32_t stream = 0x0a0b0c0e;
    CHECK(v.Encode(Dmrd(0x21, stream)).has_value());
    CHECK(v.Encode(Dmrd(0x10, stream)).has_value());
    // burst B carries an embedded LC (a talker alias block, a GPS LC): B..E go out as urfd sent them, even when a
    // later fragment of the superframe is null
    auto b = v.Encode(Dmrd(0x01, stream));
    auto c = v.Encode(WithoutEmbeddedLc(Dmrd(0x02, stream)));
    CHECK(b && c);
    if (!b || !c)
        return;
    // (but for the EMB, encoded again for the colour code)
    CHECK(*HyteraPayloadToDmrd(b->packet.data() + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN) == AsSent(Payload(), 0, 1));
    CHECK(*HyteraPayloadToDmrd(c->packet.data() + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN) ==
          AsSent(WithoutEmbeddedLc(Dmrd(0x02, stream)).payload, 0, 3));
}

// ---- colour code ----

namespace
{
// the burst of a capture line (pairs swapped back)
std::array<uint8_t, 33> CaptureBurst(const char *hex)
{
    const Bytes p = FromHex(hex);
    return *HyteraPayloadToDmrd(p.data() + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN);
}

std::array<uint8_t, 33> SentBurst(const Bytes &packet)
{
    return *HyteraPayloadToDmrd(packet.data() + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN);
}

SDmrd WithPayload(SDmrd d, const std::array<uint8_t, 33> &payload)
{
    d.payload = payload;
    return d;
}

// group call to 9001 from 1234567
const std::array<uint8_t, 9> LC_9001 = {0x00, 0x00, 0x00, 0x00, 0x23, 0x29, 0x12, 0xD6, 0x87};

int BurstBit(const std::array<uint8_t, 33> &b, int i) { return (b[i / 8] >> (7 - i % 8)) & 1; }
}   // namespace

TEST(hytera_inbound_colour_code_from_captures)
{
    // RYSEN tests/fixtures/hytera/normal_ts1.hex (4af599c): the RD985 is on colour code 1. Header and terminator
    // (slot type) and bursts B..F (8888..CCCC, EMB) carry it; burst A (7777) has no EMB
    for (const char *hex : {TS1_HEADER, TS1_TERM, TS1_D, TS1_E, TS1_F, TS1_A, TS1_B})
    {
        const Bytes p = FromHex(hex);
        CHECK_EQ(InboundColourCode(p.data(), p.size()).value_or(99), 1);
    }
    const Bytes a = FromHex(TS1_C);   // 7777, burst A
    CHECK(!InboundColourCode(a.data(), a.size()));
    const Bytes sync = FromHex(TS1_HYTERA_SYNC);
    CHECK(!InboundColourCode(sync.data(), sync.size()));
    // one damaged slot type bit: not clean, nothing learned
    Bytes bad = FromHex(TS1_HEADER);
    bad[MEDIA_PAYLOAD_OFFSET + (12 ^ 1)] ^= 0x01;
    CHECK(!InboundColourCode(bad.data(), bad.size()));
    // one damaged EMB bit
    Bytes badEmb = FromHex(TS1_D);
    badEmb[MEDIA_PAYLOAD_OFFSET + (14 ^ 1)] ^= 0x80;   // bit 112: an EMB bit
    CHECK(!InboundColourCode(badEmb.data(), badEmb.size()));
    CHECK(!InboundColourCode(bad.data(), 71));
    // the HR1065 capture is on colour code 5 (hr1065_hmtp.hex line 1, a header behind HMTP)
    const auto lines = ReadHexLines("tests/vectors/hytera/hr1065_hmtp.hex");
    CHECK(!lines.empty());
    CHECK(lines.size() >= 10);
    if (lines.size() >= 10)
    {
        CHECK_EQ(InboundColourCode(lines[0].data() + 4, lines[0].size() - 4).value_or(99), 5);   // 1111
        CHECK_EQ(InboundColourCode(lines[3].data() + 4, lines[3].size() - 4).value_or(99), 5);   // 2222
        CHECK_EQ(InboundColourCode(lines[9].data() + 14, 72).value_or(99), 5);                   // AAAA, routed HMTP
    }
    // an all-zero EMB or slot type is a codeword (colour code 0) but no evidence
    for (const char *hex : {TS1_D, TS1_HEADER})
    {
        Bytes z = FromHex(hex);
        std::fill(z.begin() + MEDIA_PAYLOAD_OFFSET, z.begin() + MEDIA_PAYLOAD_OFFSET + MEDIA_PAYLOAD_LEN, 0);
        CHECK(!InboundColourCode(z.data(), z.size()));
    }
}

TEST(hytera_outbound_default_colour_code_is_one)
{
    CHyteraVoice v(PEER_ID);
    CHECK_EQ(v.ColourCode(), 1);
    auto e = v.Encode(WithPayload(Dmrd(0x21), BptcBuildBurst(LC_9001, 1)));
    CHECK(e.has_value());
    if (!e)
        return;
    CHECK_EQ(Slice(e->packet, 20, 22), FromHex("1111"));
    CHECK_EQ(SentBurst(e->packet), BptcBuildBurst(LC_9001, 1));
}

TEST(hytera_outbound_header_and_terminator_get_the_colour_code)
{
    CHyteraVoice v(PEER_ID);
    v.SetColourCode(3);
    auto h = v.Encode(WithPayload(Dmrd(0x21), BptcBuildBurst(LC_9001, 1)));
    auto t = v.Encode(WithPayload(Dmrd(0x22), BptcBuildBurst(LC_9001, 2)));
    CHECK(h && t);
    if (!h || !t)
        return;
    // the media field at offset 20 holds the colour code in every nibble; the terminator keeps RYSEN's zeros
    CHECK_EQ(Slice(h->packet, 20, 22), FromHex("3333"));
    CHECK_EQ(Slice(t->packet, 20, 26), Bytes(6, 0));
    const auto hb = SentBurst(h->packet), tb = SentBurst(t->packet);
    CHECK_EQ(SlotTypeColourCode(hb.data(), 1).value_or(99), 3);
    CHECK_EQ(SlotTypeColourCode(tb.data(), 2).value_or(99), 3);
    CHECK_EQ(hb, BptcBuildBurst(LC_9001, 1, 3));
    CHECK_EQ(tb, BptcBuildBurst(LC_9001, 2, 3));
    std::array<uint8_t, 9> lc{};
    CHECK(BptcDecodeLc(hb.data(), lc));
    CHECK_EQ(lc, LC_9001);
}

TEST(hytera_outbound_voice_emb_gets_the_colour_code_ambe_unchanged)
{
    // the captured superframe A..F (7777..CCCC) as urfd would send it, then to a repeater on colour code 3
    const char *bursts[6] = {TS1_C, TS1_D, TS1_E, TS1_F, TS1_A, TS1_B};
    CHyteraVoice v(PEER_ID);
    v.SetColourCode(3);
    const uint32_t stream = 0x0a0b0c0f;
    CHECK(v.Encode(Dmrd(0x21, stream)).has_value());
    for (uint8_t pos = 0; pos < 6; pos++)
    {
        const auto in = CaptureBurst(bursts[pos]);
        auto e = v.Encode(WithPayload(Dmrd(pos == 0 ? 0x10 : pos, stream), in));
        CHECK(e.has_value());
        if (!e)
            continue;
        CHECK_EQ(Slice(e->packet, 20, 22), FromHex("3333"));
        const auto out = SentBurst(e->packet);
        // the AMBE bits, byte for byte as extracted, and every bit outside the EMB
        std::array<std::array<uint8_t, 9>, 3> ain{}, aout{};
        ExtractAmbe72(in.data(), ain);
        ExtractAmbe72(out.data(), aout);
        CHECK(ain == aout);
        for (int i = 0; i < 264; i++)
            if (pos == 0 || !((i >= 108 && i < 116) || (i >= 148 && i < 156)))
                CHECK_EQ(BurstBit(out, i), BurstBit(in, i));
        if (pos == 0)
            continue;   // burst A: the voice sync, unchanged
        CHECK_EQ(EmbColourCode(out.data()).value_or(99), 3);
        CHECK_EQ(Qr1676Decode(BurstEmb(out.data())).data & 7, Qr1676Decode(BurstEmb(in.data())).data & 7);
    }
}

TEST(hytera_outbound_voice_lc_fill_uses_the_colour_code)
{
    CHyteraVoice v(PEER_ID);
    v.SetColourCode(5);
    const uint32_t stream = 0x0a0b0c10;
    CHECK(v.Encode(Dmrd(0x21, stream, 1234567, 9002)).has_value());
    CHECK(v.Encode(WithoutEmbeddedLc(Dmrd(0x10, stream, 1234567, 9002))).has_value());
    const uint8_t lcss[4] = {1, 3, 3, 2};
    for (uint8_t pos = 1; pos <= 4; pos++)
    {
        auto e = v.Encode(WithoutEmbeddedLc(Dmrd(pos, stream, 1234567, 9002)));
        CHECK(e.has_value());
        if (!e)
            continue;
        const auto want = EmbBytes(5, false, lcss[pos - 1]);
        CHECK_EQ(SentEmb(e->packet), Bytes(want.begin(), want.end()));
    }
}

TEST(hytera_synthesized_terminator_and_call_start_get_the_colour_code)
{
    CHyteraVoice v(PEER_ID);
    v.SetColourCode(7);
    // a stream without header: the EEEE call start
    auto start = v.Encode(Dmrd(0x10, 0x0a0b0c11));
    CHECK(start.has_value());
    if (start)
        CHECK_EQ(Slice(start->packet, 20, 22), FromHex("7777"));
    auto t = v.SynthesizeTerm(1);
    CHECK(t.has_value());
    if (!t)
        return;
    const auto tb = SentBurst(t->packet);
    CHECK_EQ(SlotTypeColourCode(tb.data(), 2).value_or(99), 7);
    // a later change holds for what follows; values beyond 4 bits are not taken
    v.SetColourCode(0);
    CHECK_EQ(v.ColourCode(), 0);
    v.SetColourCode(16);
    CHECK_EQ(v.ColourCode(), 0);
}

TEST(hytera_outbound_colour_code_pinned_per_stream)
{
    // a colour code that changes during an outbound call holds from the next stream on
    CHyteraVoice v(PEER_ID);
    v.SetColourCode(3);
    const uint32_t stream = 0x0a0b0c12;
    auto h = v.Encode(WithPayload(Dmrd(0x21, stream), BptcBuildBurst(LC_9001, 1)));
    v.SetColourCode(5);
    auto b = v.Encode(WithPayload(Dmrd(0x01, stream), CaptureBurst(TS1_D)));
    auto t = v.Encode(WithPayload(Dmrd(0x22, stream), BptcBuildBurst(LC_9001, 2)));
    CHECK(h && b && t);
    if (!h || !b || !t)
        return;
    CHECK_EQ(EmbColourCode(SentBurst(b->packet).data()).value_or(99), 3);
    CHECK_EQ(Slice(b->packet, 20, 22), FromHex("3333"));
    CHECK_EQ(SlotTypeColourCode(SentBurst(t->packet).data(), 2).value_or(99), 3);
    auto h2 = v.Encode(WithPayload(Dmrd(0x21, stream + 1), BptcBuildBurst(LC_9001, 1)));
    CHECK(h2.has_value());
    if (h2)
        CHECK_EQ(SlotTypeColourCode(SentBurst(h2->packet).data(), 1).value_or(99), 5);
    // a stream without header (EEEE call start) pins it too, and its synthesized terminator keeps it
    auto start = v.Encode(Dmrd(0x10, 0x0a0b0c13, 1234567, 9002, 1, 123456));
    CHECK(start.has_value());
    v.SetColourCode(8);
    auto st = v.SynthesizeTerm(1);
    CHECK(st.has_value());
    if (st)
        CHECK_EQ(SlotTypeColourCode(SentBurst(st->packet).data(), 2).value_or(99), 5);
}

TEST(hytera_outbound_uncorrectable_emb_gets_its_position_lcss)
{
    // an EMB beyond correction keeps no nearest-codeword guess: PI 0 and the LCSS of the burst's position
    CHyteraVoice v(PEER_ID);
    v.SetColourCode(2);
    const uint32_t stream = 0x0a0b0c14;
    CHECK(v.Encode(Dmrd(0x21, stream)).has_value());
    CHECK(v.Encode(Dmrd(0x10, stream)).has_value());
    const uint8_t lcss[5] = {1, 3, 3, 2, 0};
    for (uint8_t pos = 1; pos <= 5; pos++)
    {
        auto in = CaptureBurst(TS1_D);   // embedded LC present: the EMB is rewritten, not filled
        in[13] ^= 0x0E;                  // bits 108..110: three EMB bit errors, beyond QR(16,7)
        auto e = v.Encode(WithPayload(Dmrd(pos, stream), in));
        CHECK(e.has_value());
        if (!e)
            continue;
        const auto want = EmbBytes(2, false, lcss[pos - 1]);
        CHECK_EQ(SentEmb(e->packet), Bytes(want.begin(), want.end()));
    }
}
