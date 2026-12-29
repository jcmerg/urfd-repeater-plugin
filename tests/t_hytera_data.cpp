// Hytera data: captured SMS of an RD985 <-> DMRD
//
// After the SMS tests of RYSEN tests/test_hytera_inbound.py (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#include <string>
#include <vector>

#include "core/ColourCode.h"
#include "core/DataBurst.h"
#include "hytera/HyteraConst.h"
#include "hytera/HyteraData.h"
#include "hytera/HyteraVoice.h"
#include "hytera/HyteraWire.h"
#include "tests/check.h"
#include "tests/hex.h"

using namespace RPT_NS;

namespace
{
constexpr uint32_t PEER_ID = 123456;
std::vector<Bytes> Capture(const char *name) { return ReadHexLines(std::string("tests/vectors/hytera/") + name); }

std::vector<SDmrd> TrAll(CHyteraData &d, const std::vector<Bytes> &packets, Clock now = 1.0)
{
    std::vector<SDmrd> out;
    for (const Bytes &p : packets)
        if (auto x = d.Translate(p.data(), p.size(), PEER_ID, now += 0.06))
            out.push_back(*x);
    return out;
}

Bytes Field(const Bytes &p, size_t at, size_t len) { return Bytes(p.begin() + at, p.begin() + at + len); }
}

TEST(hytera_private_sms_to_dmrd)
{
    CHyteraData d;
    const auto in = TrAll(d, Capture("sms_private_hello_ts1.hex"));
    const uint8_t types[] = {3, 3, 3, 3, 6, 7, 7, 7, 7, 7};
    CHECK_EQ(in.size(), size_t(10));
    for (size_t i = 0; i < in.size() && i < 10; i++)
    {
        CHECK_EQ(int(in[i].dtypeVseq), int(types[i]));
        CHECK(in[i].unit && in[i].slot == 1 && in[i].frameType == 2 && in[i].rptr == PEER_ID);
        CHECK(in[i].src == 1234567 && in[i].dst == 1234568);
        CHECK(in[i].streamId != 0 && in[i].streamId == in[0].streamId);
        CHECK_EQ(int(in[i].seq), int(uint8_t(in[0].seq + i)));
    }
    // the header tells the blocks: it ends with the fifth
    CDataPacketEnd end;
    for (size_t i = 0; i < in.size(); i++)
        CHECK_EQ(end.Add(DataBurstOctets(in[i].payload, in[i].dtypeVseq), in[i].dtypeVseq), i == 9);
    // the next message of the same stations is a stream of its own
    const auto next = TrAll(d, Capture("sms_private_long_ts1.hex"), 3.0);
    CHECK_EQ(next.size(), size_t(16));
    if (!next.empty() && !in.empty())
        CHECK(next.front().streamId != in[0].streamId && next.back().streamId == next.front().streamId);
}

TEST(hytera_rate34_block_has_the_type_of_its_burst)
{
    CHyteraData d;
    auto lines = Capture("sms_private_pd685g_34_ts2.hex");
    const auto in = TrAll(d, lines);
    CHECK_EQ(in.size(), size_t(1));
    if (in.size() == 1)
        CHECK(in[0].dtypeVseq == 8 && in[0].slot == 2 && in[0].src == 1234568 && in[0].dst == 1234567);
    // the same burst again is one the network doubled
    CHECK(TrAll(d, lines, 1.1).empty());
    // the slot type of the packet says rate 1/2, the burst rate 3/4
    CHyteraData e;
    lines[0][18] = lines[0][19] = 0x55;
    const auto b = TrAll(e, lines);
    CHECK(b.size() == 1 && b[0].dtypeVseq == 8);
    // not the form that is known
    lines[0].pop_back();
    CHECK(TrAll(e, lines, 9.0).empty());
}

TEST(hytera_sms_keeps_its_captured_form)
{
    for (const char *name : {"sms_private_hello_ts1.hex", "sms_private_long_ts1.hex", "sms_private_pd685g_34_ts2.hex"})
    {
        CHyteraData d;
        const auto lines = Capture(name);
        const auto in = TrAll(d, lines);
        CHECK_EQ(in.size(), lines.size());
        for (size_t i = 0; i < in.size() && i < lines.size(); i++)
        {
            const Bytes out = d.Encode(in[i], 5);
            CHECK_EQ(out.size(), MEDIA_MIN_LEN);
            if (out.size() != MEDIA_MIN_LEN)
                return;
            CHECK_EQ(int(out[MEDIA_SEQUENCE_OFFSET]), int(i));
            CHECK_EQ(int(out[MEDIA_PACKET_TYPE_OFFSET]), 1);
            for (size_t at : {MEDIA_TIMESLOT_OFFSET, MEDIA_SLOT_TYPE_OFFSET})
                CHECK(Field(out, at, 2) == Field(lines[i], at, 2));
            CHECK(MediaRadioIds(out.data(), out.size()) == MediaRadioIds(lines[i].data(), lines[i].size()));
            CHECK(MediaCallType(out.data(), out.size()) == uint8_t(CALL_PRIVATE));
            // the burst is the radio's, on the repeater's colour code
            auto got = *HyteraPayloadToDmrd(&out[MEDIA_PAYLOAD_OFFSET], MEDIA_PAYLOAD_LEN);
            auto want = *HyteraPayloadToDmrd(&lines[i][MEDIA_PAYLOAD_OFFSET], MEDIA_PAYLOAD_LEN);
            CHECK(SlotTypeColourCode(got.data(), in[i].dtypeVseq) == uint8_t(5));
            CHECK(DataBurstOctets(got, in[i].dtypeVseq) == DataBurstOctets(want, in[i].dtypeVseq));
        }
        SDmrd again = in.at(0);
        again.streamId++;
        again.unit = false;     // to a group
        const Bytes out = d.Encode(again, 5);
        CHECK(out.at(MEDIA_SEQUENCE_OFFSET) == 0 && out.at(MEDIA_CALL_TYPE_OFFSET) == CALL_GROUP);
    }
}
