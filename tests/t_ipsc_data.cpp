// IPSC data: packets and bursts of an XPR 8400
//
// The packets and the DMR bursts they stand for are from ipsc2mmdvm ccc0c69, internal/ipsc/rig_capture_test.go
// (MIT, Copyright (c) 2025-2026 Jacob McSwain): captures of a Motorola XPR 8400 on colour code 7.
// The IDs in them are replaced by 123456 (the repeater), 1234567 and 1234568 (radios), with the CRCs and the
// header burst that go with these
#include <algorithm>
#include <cmath>
#include <string>
#include <tuple>
#include <vector>

#include "core/ColourCode.h"
#include "core/DataBurst.h"
#include "ipsc/IpscConst.h"
#include "ipsc/IpscData.h"
#include "tests/check.h"
#include "tests/hex.h"

using namespace RPT_NS;

namespace
{
constexpr uint32_t PEER = 123456, RADIO = 1234567;
// a confirmed message of one rate 3/4 block on TS2, and the packet that ends it
const char *HEADER = "840001e2408012d68712d6870100006ca62080dd6c5461006e330000000006c0000a800a006043a212d68712d687810039d7007646fc";
const char *BLOCK34 = "840001e2408012d68712d6870100006ca660805e6c55610070130000000008c0000d800a0090444d52474f20544553540000a3ecda7c002e007846cf";
const char *SYNC_LOST = "840001e2408012d68712d6870100006ca660805e6c56610071f30000000013800000";
const char *HEADER_BURST = "137204f75336933a8092b7a35dadff57d75df5de689c71df8083434d88c68f2693";
const char *BLOCK34_BURST = "2c3c2a3cf259f24919d542edde1dff57d75df5d7d42efea77a2f9de704bf0f2c4e";
// a response with one rate 1/2 block
const char *RESPONSE = "840001e2407412d68812d6870100006bc22080ddd7133445d8f20000000006c0000a800a006001a012d68712d6888180ee990076496f";
const char *BLOCK12 = "840001e2407412d68812d6870100006bc260805ed7143445dad20000000007c0000a800a0060b5ffffffffffffff0f341fd70077497f";
// a preamble, and a block the repeater could not decode (its CRC status bit is set)
const char *PREAMBLE = "840001e2405712d68712d687010000093420805d4c68706950260000000003c0000a800a0060bd00800412d68712d68733d2007348cd";
// an unconfirmed message of one rate 3/4 block to talkgroup 9 on TS2, its block with the CRC status bit set, and the
// two packets behind it
const char *GROUP_HEADER = "830001e2400412d68700000901000008972080dd0dc177f60fa00000000006c0000a800a006082a400000912d68781009cee00764898";
const char *GROUP_BLOCK34 = "830001e2400412d687000009010000089760805e0dc277f611800000000008c2000d800a009052474f205445535400000000bd3e6a6c444d0078488b";
const char *GROUP_BEHIND[] = {"830001e2400412d687000009010000089720805d0dc377f613600000000026c00003800200004883",
                              "830001e2400412d687000009010000089720805d0dc477f615400000000026c00003800200004897"};
const char *RAW = "840001e2405512d68812d6870100007f1b40805e31d16224394d0000000008420010804a0090df56803c7bc828850bd5eadf4d860390a50c0078e5a6f28fc6965cf0";

std::array<uint8_t, 33> Burst(const char *hex)
{
    std::array<uint8_t, 33> b{};
    const Bytes in = FromHex(hex);
    std::copy(in.begin(), in.end(), b.begin());
    return b;
}

std::optional<SDmrd> Tr(CIpscData &d, const char *hex)
{
    const Bytes p = FromHex(hex);
    return d.Translate(p.data(), p.size(), PEER);
}

// what urfd gives for a repeater: private data on TS2
SDmrd Out(const char *burst, uint8_t dataType, uint32_t stream = 0x11223344)
{
    SDmrd d;
    d.src = d.dst = RADIO;
    d.slot = 2;
    d.unit = true;
    d.frameType = 2;
    d.dtypeVseq = dataType;
    d.streamId = stream;
    d.payload = Burst(burst);
    return d;
}

struct SOutbound
{
    CIpscData data{PEER};
    std::vector<Bytes> sent;
    SOutbound()
    {
        data.SetColourCode(7);
        data.SetSend([this](const Bytes &p) { sent.push_back(p); });
    }
};

uint32_t Be32(const Bytes &p, size_t at) { return uint32_t(p[at]) << 24 | uint32_t(p[at + 1]) << 16 | uint32_t(p[at + 2]) << 8 | p[at + 3]; }

// the packet without what each call draws anew (call seq, call control, RTP sequence and time) and the RSSI, which
// urfd does not have
Bytes Fixed(Bytes p)
{
    p[5] = 0;
    for (size_t i = 13; i < 17; i++)
        p[i] = 0;
    for (size_t i = 20; i < 26; i++)
        p[i] = 0;
    if (p.size() > 34)
        p[p.size() - 2] = p[p.size() - 1] = 0;
    return p;
}
}

TEST(data_burst_is_coded_as_the_repeater_had_it)
{
    for (const auto &c : {std::make_tuple(HEADER, HEADER_BURST, DT_DATA_HEADER), std::make_tuple(BLOCK34, BLOCK34_BURST, DT_RATE_34)})
    {
        const Bytes p = FromHex(std::get<0>(c));
        const uint8_t type = std::get<2>(c);
        Bytes octets(p.begin() + 38, p.begin() + 38 + DataOctets(type));
        if (type == DT_RATE_34)     // rotated in the packet
            std::rotate(octets.begin(), octets.end() - 2, octets.end());
        const auto burst = Burst(std::get<1>(c));
        CHECK(BuildDataBurst(octets.data(), type, 7) == burst);
        CHECK(DataBurstOctets(burst, type) == octets);
        // two bits wrong on the air
        auto damaged = burst;
        damaged[2] ^= 0x10;
        damaged[27] ^= 0x04;
        CHECK(DataBurstOctets(damaged, type) == octets);
    }
}

TEST(data_packet_end_follows_the_header)
{
    const auto header = [](uint8_t dpf, uint8_t sap, uint8_t blocks)
    {
        Bytes h(12, 0);
        h[0] = dpf;
        h[1] = uint8_t(sap << 4);
        h[8] = uint8_t(0x80 | blocks);
        return h;
    };
    const Bytes block(12, 0);
    CDataPacketEnd e;
    CHECK(!e.Add(block, DT_RATE_12));                 // without a header nobody knows
    CHECK(!e.Add(header(2, 4, 2), DT_DATA_HEADER));
    CHECK(!e.Add(Bytes(12, 0), DT_CSBK));
    CHECK(!e.Add(block, DT_RATE_12));
    CHECK(e.Add(block, DT_RATE_12));
    CHECK(!e.Add(block, DT_RATE_12));
    CHECK(e.Add(header(1, 4, 0), DT_DATA_HEADER));    // an acknowledgement is a header alone
    // a second header counts as one of the blocks (SAP 9), also when it did not come
    CHECK(!e.Add(header(3, 9, 2), DT_DATA_HEADER));
    CHECK(!e.Add(header(15, 0, 0), DT_DATA_HEADER));
    CHECK(e.Add(block, DT_RATE_34));
    CHECK(!e.Add(header(3, 9, 2), DT_DATA_HEADER));
    CHECK(e.Add(block, DT_RATE_34));
    // defined short data has its number in the first two octets
    Bytes sd = header(13, 10, 0);
    sd[0] |= 0x10;
    sd[1] |= 0x01;
    CHECK(!e.Add(sd, DT_DATA_HEADER));
    for (int i = 0; i < 16; i++)
        CHECK(!e.Add(block, DT_RATE_12));
    CHECK(e.Add(block, DT_RATE_12));
}

TEST(ipsc_private_data_to_dmrd)
{
    CIpscData d(PEER);
    const auto h = Tr(d, HEADER), b = Tr(d, BLOCK34);
    CHECK(h && b);
    if (!h || !b)
        return;
    for (const auto *x : {&*h, &*b})
    {
        CHECK(x->unit && x->slot == 2 && x->src == RADIO && x->dst == RADIO && x->rptr == PEER && x->frameType == 2);
        CHECK(x->streamId != 0 && x->streamId == h->streamId);
    }
    CHECK_EQ(int(h->dtypeVseq), 6);
    CHECK_EQ(int(b->dtypeVseq), 8);
    CHECK_EQ(int(b->seq), int(h->seq) + 1);
    // the DMRD is on colour code 1 as that of voice, else the burst of the air
    auto want = Burst(HEADER_BURST);
    SetBurstSlotType(want.data(), 1, 6);
    CHECK(h->payload == want);
    want = Burst(BLOCK34_BURST);
    SetBurstSlotType(want.data(), 1, 8);
    CHECK(b->payload == want);
    CHECK(!Tr(d, SYNC_LOST));
    // the next call is another stream
    const auto r = Tr(d, RESPONSE), r2 = Tr(d, BLOCK12);
    CHECK(r && r2 && r->streamId != h->streamId && r2->streamId == r->streamId);
    if (r2)
    {
        const Bytes p = FromHex(BLOCK12);
        CHECK_EQ(int(r2->dtypeVseq), 7);
        CHECK(DataBurstOctets(r2->payload, 7) == Bytes(p.begin() + 38, p.begin() + 50));
    }
    const auto c = Tr(d, PREAMBLE);
    CHECK(c && c->dtypeVseq == 3 && c->slot == 2);
}

TEST(ipsc_group_data_to_dmrd_and_back)
{
    CIpscData in(PEER);
    const auto h = Tr(in, GROUP_HEADER), b = Tr(in, GROUP_BLOCK34);
    CHECK(h && b);
    if (!h || !b)
        return;
    for (const char *p : GROUP_BEHIND)
        CHECK(!Tr(in, p));
    for (const auto *x : {&*h, &*b})
        CHECK(!x->unit && x->slot == 2 && x->src == RADIO && x->dst == 9 && x->frameType == 2 && x->streamId == h->streamId);
    CHECK(h->dtypeVseq == 6 && b->dtypeVseq == 8);

    SOutbound o;
    o.data.HandleOutbound(*h, 10.0);
    o.data.HandleOutbound(*b, 10.06);
    o.data.Poll(10.061);
    CHECK_EQ(o.sent.size(), size_t(2));
    if (o.sent.size() != 2)
        return;
    Bytes block = FromHex(GROUP_BLOCK34);
    block[31] = 0xC0;
    CHECK(Fixed(o.sent[0]) == Fixed(FromHex(GROUP_HEADER)));
    CHECK(Fixed(o.sent[1]) == Fixed(block));
    // one that breaks off ends as a group call, and a private one behind it is private
    o.data.HandleOutbound(*h, 20.0);
    o.data.HandleOutbound(Out(HEADER_BURST, 6, 5), 20.01);
    o.data.Poll(30.0);
    CHECK(o.sent.size() >= 5 && o.sent[3][0] == GROUP_DATA && o.sent[3][30] == 0x13 && o.sent[4][0] == PRIVATE_DATA);
}

TEST(ipsc_data_that_carries_no_burst)
{
    CIpscData d(PEER);
    // cut anywhere
    for (const char *hex : {HEADER, BLOCK34, BLOCK12})
    {
        const Bytes p = FromHex(hex);
        for (size_t n = 0; n < 38 + DataOctets(p[30]); n++)
            CHECK(!d.Translate(p.data(), n, PEER));
    }
    // a type that the plugin does not carry (0x1F is a raw block), and a length that is not the type's
    for (uint8_t type : {0x00, 0x04, 0x05, 0x09, 0x0A, 0x1F, 0x26})
    {
        Bytes p = FromHex(HEADER);
        p[30] = type;
        CHECK(!d.Translate(p.data(), p.size(), PEER));
    }
    Bytes p = FromHex(BLOCK34);
    p[37] = 0x60;
    CHECK(!d.Translate(p.data(), p.size(), PEER));
    CHECK(Tr(d, RAW).has_value());   // 18 octets that did not decode: their CRC tells the receiver
}

TEST(dmrd_to_ipsc_private_data)
{
    SOutbound o;
    o.data.HandleOutbound(Out(HEADER_BURST, 6), 10.0);
    CHECK_EQ(o.sent.size(), size_t(1));   // at once
    o.data.HandleOutbound(Out(BLOCK34_BURST, 8), 10.06);
    o.data.Poll(10.061);
    CHECK_EQ(o.sent.size(), size_t(2));
    if (o.sent.size() != 2)
        return;
    CHECK(Fixed(o.sent[0]) == Fixed(FromHex(HEADER)));
    CHECK(Fixed(o.sent[1]) == Fixed(FromHex(BLOCK34)));   // with the end flag
    CHECK_EQ(int(o.sent[1][5]), int(o.sent[0][5]));
    CHECK_EQ(Be32(o.sent[1], 13), Be32(o.sent[0], 13));
    CHECK_EQ(uint16_t(Be32(o.sent[1], 18)), uint16_t(Be32(o.sent[0], 18) + 1));
    CHECK_EQ(Be32(o.sent[1], 22), Be32(o.sent[0], 22) + 480);
    CHECK(std::isinf(o.data.NextDeadline()));
}

TEST(ipsc_data_call_without_its_last_block_is_ended)
{
    SOutbound o;
    o.data.HandleOutbound(Out(HEADER_BURST, 6), 10.0);
    CHECK_EQ(o.data.NextDeadline(), 10.0 + OUTBOUND_GAP_TIMEOUT_S);
    o.data.Poll(11.5);
    CHECK_EQ(o.sent.size(), size_t(1));
    o.data.Poll(11.61);
    CHECK_EQ(o.sent.size(), size_t(2));
    if (o.sent.size() == 2)
        CHECK(Fixed(o.sent[1]) == Fixed(FromHex(SYNC_LOST)));
}

TEST(ipsc_data_waits_for_the_repeaters_hang_time)
{
    SOutbound o;
    o.data.HandleOutbound(Out(HEADER_BURST, 6, 1), 10.0);
    o.data.HandleOutbound(Out(BLOCK34_BURST, 8, 1), 10.06);
    o.data.Poll(10.06);
    CHECK_EQ(o.sent.size(), size_t(2));
    // the next call, all at once: each burst goes, 60 ms apart
    o.data.HandleOutbound(Out(HEADER_BURST, 6, 2), 10.1);
    o.data.HandleOutbound(Out(BLOCK34_BURST, 8, 2), 10.1);
    o.data.Poll(11.2);
    CHECK_EQ(o.sent.size(), size_t(2));
    CHECK(std::fabs(o.data.NextDeadline() - 11.26) < 1e-6);
    o.data.Poll(11.27);
    CHECK_EQ(o.sent.size(), size_t(3));
    o.data.Poll(11.33);
    CHECK_EQ(o.sent.size(), size_t(4));
    if (o.sent.size() == 4)
        CHECK(o.sent[2][5] != o.sent[0][5] && Be32(o.sent[2], 13) != Be32(o.sent[0], 13));
    // after voice on the slot; the other slot does not wait
    o.data.VoiceOut(2, 20.0);
    o.data.HandleOutbound(Out(HEADER_BURST, 6, 3), 20.5);
    SDmrd other = Out(HEADER_BURST, 6, 4);
    other.slot = 1;
    o.data.HandleOutbound(other, 20.5);
    CHECK_EQ(o.sent.size(), size_t(5));
    o.data.Poll(20.0 + DATA_AFTER_VOICE_S + 0.001);
    CHECK_EQ(o.sent.size(), size_t(7));   // and the end of the other slot's call, whose block did not come
    // voice never waits: what is left of the message goes nowhere
    o.data.HandleOutbound(Out(BLOCK34_BURST, 8, 3), 22.701);
    o.data.VoiceOut(2, 22.71);
    const size_t before = o.sent.size();
    o.data.Poll(23.0);
    CHECK_EQ(o.sent.size(), before);
}

TEST(ipsc_data_that_waits_has_a_limit)
{
    SOutbound o;
    CHECK(o.data.VoiceOut(2, 10.0).empty());
    for (size_t i = 0; i < DATA_MAX_QUEUE; i++)
        CHECK(o.data.HandleOutbound(Out(BLOCK34_BURST, 8, 1), 10.0));
    CHECK(!o.data.HandleOutbound(Out(HEADER_BURST, 6, 2), 10.0));
    CHECK(o.data.Waiting() == (std::vector<uint32_t>{1}));
    SDmrd other = Out(HEADER_BURST, 6, 3);
    other.slot = 1;
    CHECK(o.data.HandleOutbound(other, 10.0));    // a queue for each slot
    o.data.Poll(10.0 + DATA_AFTER_VOICE_S + 0.001);
    CHECK(o.data.HandleOutbound(Out(HEADER_BURST, 6, 2), 12.71));
}

// the packet that ends a call which broke off is no burst of its message
TEST(ipsc_data_end_packet_does_not_keep_a_message_waiting)
{
    SOutbound o;
    o.data.HandleOutbound(Out(HEADER_BURST, 6, 1), 10.0);
    o.data.HandleOutbound(Out(HEADER_BURST, 6, 2), 10.01);   // ends the first, at 10.06
    CHECK_EQ(o.sent.size(), size_t(1));
    CHECK(o.data.Waiting() == (std::vector<uint32_t>{2}));
    CHECK(o.data.VoiceOut(2, 10.02) == (std::vector<uint32_t>{2}));
    CHECK(o.data.Waiting().empty());
}

// urfd answers a position: its acknowledgement is a header alone and ends its call, the request behind it is a call
// of its own that waits until the repeater takes one
TEST(ipsc_data_answers_of_urfd)
{
    SOutbound o;
    const Bytes ack = FromHex("0140" "12d687" "12d688" "0008" "0000");
    SDmrd a = Out(HEADER_BURST, 6, 1);
    a.payload = BuildDataBurst(ack.data(), DT_DATA_HEADER, 1);
    o.data.HandleOutbound(a, 10.0);
    o.data.HandleOutbound(Out(HEADER_BURST, 6, 2), 10.06);
    o.data.HandleOutbound(Out(BLOCK34_BURST, 8, 2), 10.12);
    CHECK_EQ(o.sent.size(), size_t(1));
    CHECK(o.data.Waiting() == (std::vector<uint32_t>{2}));
    o.data.Poll(10.0 + DATA_AFTER_DATA_S + 0.07);
    CHECK_EQ(o.sent.size(), size_t(3));
    if (o.sent.size() != 3)
        return;
    CHECK(o.sent[0][17] & END_MSK);
    CHECK(Bytes(o.sent[0].begin() + 38, o.sent[0].begin() + 50) == ack);
    CHECK(!(o.sent[1][17] & END_MSK) && (o.sent[2][17] & END_MSK));
    CHECK(o.sent[1][5] != o.sent[0][5] && o.sent[2][5] == o.sent[1][5]);
}
