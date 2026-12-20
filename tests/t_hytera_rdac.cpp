// Hytera RDAC: metadata parsers, HRNP builders, live RSSI and the identification exchange
//
// Ports of RYSEN tests/test_hytera_inbound.py (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#include <array>

#include "tests/check.h"
#include "tests/hex.h"
#include "tests/hytera_rdac_fixture.h"
#include "hytera/HyteraConst.h"
#include "hytera/HyteraRdac.h"

using namespace RPT_NS;

namespace {

// value from the capture RDAC_CAPTURE_RSSI_* (tests/hytera_rdac_fixture.h), RYSEN tests/test_hytera_inbound.py (4af599c)
constexpr uint32_t CAPTURE_ID = 235287;
constexpr uint32_t TEST_ID = 123456;
constexpr const char *TEST_CALL = "N0CALL";

Bytes Arr(const std::array<uint8_t, 12> &a) { return Bytes(a.begin(), a.end()); }

struct SRig
{
    std::vector<Bytes> sent;
    CHyteraRdac rdac{[this](const Bytes &b) { sent.push_back(b); }};

    // feeds the exchange as the master does: AcceptId() after the ID event
    std::vector<CHyteraRdac::EEvent> Exchange(uint32_t id)
    {
        std::vector<CHyteraRdac::EEvent> events;
        for (const Bytes &r : RdacExchangeResponses(id, TEST_CALL))
        {
            auto e = rdac.Received(r.data(), r.size(), true, 0);
            events.push_back(e);
            if (e == CHyteraRdac::EEvent::ID)
                rdac.AcceptId();
        }
        return events;
    }
    void Feed(const Bytes &b, bool identify = false, uint32_t peer = 0) { rdac.Received(b.data(), b.size(), identify, peer); }
};

} // namespace

TEST(rdac_builders_match_ipsc2_capture)
{
    CHECK_EQ(BuildRdacRssiRequest(6), FromHex(RDAC_CAPTURE_RSSI_REQUEST));
    CHECK_EQ(BuildHrnpAck(6), FromHex(RDAC_CAPTURE_HRNP_ACK_6));
}

TEST(rdac_rssi_reply_parses)
{
    Bytes reply = FromHex(RDAC_CAPTURE_RSSI_REPLY);
    auto r = ParseRdacRssi(reply.data(), reply.size());
    CHECK(r.has_value());
    CHECK_EQ(r->repeaterId, CAPTURE_ID);
    CHECK_EQ(r->ts1, 0);
    CHECK_EQ(r->ts2, 71);
    Bytes later = FromHex(RDAC_CAPTURE_RSSI_LATER);
    auto l = ParseRdacRssi(later.data(), later.size());
    CHECK(l.has_value());
    CHECK_EQ(l->ts2, 84);
    reply[30] ^= 0xff;
    CHECK(!ParseRdacRssi(reply.data(), reply.size()));
}

TEST(rdac_rssi_byte_window)
{
    CHECK_EQ(RdacRssiByte(-200.0f), 0);
    CHECK_EQ(RdacRssiByte(-29.0f), 0);
    CHECK_EQ(RdacRssiByte(-30.0f), 30);
    CHECK_EQ(RdacRssiByte(-150.0f), 150);
    CHECK_EQ(RdacRssiByte(-71.4f), 71);
}

TEST(rdac_metadata_parsers_reject_short_packets)
{
    const uint8_t p[] = {0x7e, 0x04, 0x00, 0x00};
    CHECK(!ParseRdacIdentity(p, sizeof p));
    CHECK(!ParseRdacChannel(p, sizeof p));
}

TEST(rdac_identity_and_channel_parse)
{
    Bytes id = RdacIdentityPacket(TEST_ID, TEST_CALL);
    auto i = ParseRdacIdentity(id.data(), id.size());
    CHECK(i.has_value());
    CHECK_EQ(i->repeaterId, TEST_ID);
    CHECK(i->firmware == "A9.00.00.000");
    CHECK(i->callsign == TEST_CALL);
    CHECK(i->hardware == "RD985-00000000-000000-U1-0-A");
    CHECK(i->serial == "0000000001");
    Bytes ch = RdacChannelPacket();
    auto c = ParseRdacChannel(ch.data(), ch.size());
    CHECK(c.has_value());
    CHECK_EQ(c->modeRaw, 3);
    CHECK_EQ(c->txHz, 439500000u);
    CHECK_EQ(c->rxHz, 430500000u);
}

TEST(rdac_utf16_fields)
{
    Bytes id = RdacIdentityPacket(TEST_ID, "  N0CALL \t");
    CHECK(ParseRdacIdentity(id.data(), id.size())->callsign == "N0CALL");
    id[88] = 0x3d; id[89] = 0xd8;   // lone high surrogate: invalid UTF-16 gives ""
    id[90] = 0x41; id[91] = 0x00;
    CHECK(ParseRdacIdentity(id.data(), id.size())->callsign == "");
    id[88] = 0xe4; id[89] = 0x00;   // U+00E4 as UTF-8
    id[90] = 0x00; id[91] = 0x00;
    CHECK(ParseRdacIdentity(id.data(), id.size())->callsign == "\xc3\xa4");
}

TEST(rdac_identity_sequence_requests_capture_validated_steps)
{
    SRig r;
    const Bytes zero = {0x00};
    r.Feed(zero, true);
    CHECK_EQ(r.sent.back(), Arr(RDAC_STEP0_REQUEST));
    r.Feed(Bytes(RDAC_STEP0_RESPONSE.begin(), RDAC_STEP0_RESPONSE.end()), true);
    CHECK_EQ(r.sent.back(), Bytes(RDAC_STEP1_REQUEST.begin(), RDAC_STEP1_REQUEST.end()));
    r.Feed(Bytes(RDAC_STEP1_RESPONSE.begin(), RDAC_STEP1_RESPONSE.end()), true);
    Bytes id = RdacIdPacket(CAPTURE_ID);
    CHECK(r.rdac.Received(id.data(), id.size(), true, 0) == CHyteraRdac::EEvent::ID);
    CHECK_EQ(r.rdac.Step(), 3);   // the master has not accepted yet
    CHECK_EQ(r.rdac.RepeaterId(), CAPTURE_ID);
    size_t before = r.sent.size();
    r.rdac.AcceptId();
    CHECK_EQ(r.sent.size(), before + 1);
    CHECK_EQ(r.sent.back(), Arr(RDAC_STEP3_REQUEST));
    CHECK_EQ(r.rdac.Step(), 4);
}

TEST(rdac_keepalive_does_not_restart_active_exchange)
{
    SRig r;
    r.Exchange(TEST_ID);
    r.rdac.Restart();
    const Bytes zero = {0x00};
    r.Feed(zero, true);   // step 1 now
    CHECK_EQ(r.rdac.Step(), 1);
    r.sent.clear();
    r.Feed(zero, true);
    CHECK_EQ(r.rdac.Step(), 1);
    CHECK(r.sent.empty());
}

TEST(rdac_metadata_complete_after_full_exchange)
{
    SRig r;
    auto events = r.Exchange(TEST_ID);
    CHECK_EQ(events.size(), 13u);
    int identity = 0, complete = 0, id = 0;
    for (auto e : events)
    {
        identity += e == CHyteraRdac::EEvent::IDENTITY;
        complete += e == CHyteraRdac::EEvent::COMPLETE;
        id += e == CHyteraRdac::EEvent::ID;
    }
    CHECK_EQ(identity, 1);
    CHECK_EQ(complete, 1);
    CHECK_EQ(id, 1);
    CHECK_EQ(r.rdac.Step(), 14);
    const SRdacMeta &m = r.rdac.Meta();
    CHECK(m.firmware == "A9.00.00.000");
    CHECK(m.callsign == TEST_CALL);
    CHECK(m.hardware == "RD985-00000000-000000-U1-0-A");
    CHECK(m.serial == "0000000001");
    CHECK(m.channel.has_value());
    CHECK_EQ(m.channel->modeRaw, 3);
    CHECK_EQ(m.channel->txHz, 439500000u);
    CHECK_EQ(m.channel->rxHz, 430500000u);
    CHECK_EQ(r.sent.back(), Arr(RDAC_STEP12_REQUEST_1));
}

TEST(rdac_transport_ack_resyncs_sequence)
{
    SRig r;
    r.Exchange(TEST_ID);
    r.Feed(FromHex(RDAC_CAPTURE_CALL_START));   // arms polling
    r.rdac.PollRssi(1.0);                       // seq 0x16 polled, next 0x17 = 23
    r.Feed(FromHex(RDAC_CAPTURE_REPEATER_ACK)); // ack of seq 5, not the polled one: resync
    r.sent.clear();
    r.rdac.PollRssi(2.0);
    CHECK_EQ(r.sent.size(), 1u);
    CHECK_EQ(r.sent[0], BuildRdacRssiRequest(5));
}

TEST(rdac_call_state_acks_and_arms_polling)
{
    SRig r;
    r.Exchange(TEST_ID);
    r.sent.clear();
    r.rdac.PollRssi(1.0);   // not armed yet
    CHECK(r.sent.empty());
    r.Feed(FromHex(RDAC_CAPTURE_CALL_START));
    CHECK_EQ(r.sent.size(), 1u);
    CHECK_EQ(r.sent.back(), BuildHrnpAck(5));
    r.rdac.PollRssi(1.0);
    CHECK_EQ(r.sent.size(), 2u);
    CHECK_EQ(r.sent.back(), BuildRdacRssiRequest(0x16));
    r.rdac.PollRssi(1.5);
    CHECK_EQ(r.sent.size(), 2u);
    r.rdac.PollRssi(2.0);
    CHECK_EQ(r.sent.size(), 3u);
    CHECK_EQ(r.sent.back(), BuildRdacRssiRequest(0x17));
}

TEST(rdac_sequence_wraps_past_zero)
{
    SRig r;
    r.Exchange(TEST_ID);
    r.Feed(FromHex(RDAC_CAPTURE_CALL_START));
    // an ack with 0xffff moves the counter there
    Bytes ack = FromHex(RDAC_CAPTURE_REPEATER_ACK);
    ack[6] = 0xff; ack[7] = 0xff;
    r.Feed(ack);
    r.sent.clear();
    r.rdac.PollRssi(1.0);
    CHECK_EQ(r.sent.back(), BuildRdacRssiRequest(0xffff));
    r.rdac.PollRssi(2.0);
    CHECK_EQ(r.sent.back(), BuildRdacRssiRequest(1));
}

TEST(rdac_rssi_reply_acked_and_stored)
{
    SRig r;
    r.Exchange(TEST_ID);
    r.Feed(FromHex(RDAC_CAPTURE_CALL_START));
    r.sent.clear();
    r.Feed(FromHex(RDAC_CAPTURE_RSSI_REPLY), false, TEST_ID);   // another repeater: ignored
    CHECK_EQ(r.rdac.Rssi(2), 0);
    CHECK(r.sent.empty());
    r.Feed(FromHex(RDAC_CAPTURE_RSSI_REPLY), false, CAPTURE_ID);
    CHECK_EQ(r.rdac.Rssi(1), 0);
    CHECK_EQ(r.rdac.Rssi(2), 71);
    CHECK_EQ(r.sent.size(), 1u);
    CHECK_EQ(r.sent.back(), BuildHrnpAck(6));
    // a call-state event that ends the call clears the levels
    Bytes end = FromHex(RDAC_CAPTURE_CALL_START);
    end[end.size() - 3] = 0;
    r.Feed(end);
    CHECK_EQ(r.rdac.Rssi(2), 0);
}

TEST(rdac_restart_after_stall)
{
    SRig r;
    const Bytes zero = {0x00};
    r.Feed(zero, true);
    CHECK_EQ(r.rdac.Step(), 1);
    r.rdac.Restart();
    CHECK_EQ(r.rdac.Step(), 0);
    r.sent.clear();
    r.Feed(zero, true);
    CHECK_EQ(r.sent.size(), 1u);
    CHECK_EQ(r.sent.back(), Arr(RDAC_STEP0_REQUEST));
}

TEST(rdac_id_event_even_when_peer_known)
{
    SRig r;
    for (const Bytes &b : {Bytes{0x00}, Bytes(RDAC_STEP0_RESPONSE.begin(), RDAC_STEP0_RESPONSE.end()),
                           Bytes(RDAC_STEP1_RESPONSE.begin(), RDAC_STEP1_RESPONSE.end())})
        r.Feed(b, true, 123457);
    Bytes id = RdacIdPacket(TEST_ID);
    CHECK(r.rdac.Received(id.data(), id.size(), true, 123457) == CHyteraRdac::EEvent::ID);
    CHECK_EQ(r.rdac.RepeaterId(), TEST_ID);
}
