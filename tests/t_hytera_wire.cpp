// Hytera wire helpers: P2P negotiation, HMTP envelopes, media body fields
//
// Ports of RYSEN tests/test_hytera_phase1.py and test_hytera_inbound.py (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#include "tests/check.h"
#include "tests/hex.h"
#include "hytera/HyteraConst.h"
#include "hytera/HyteraWire.h"

using namespace RPT_NS;

static Bytes P2pPacket(uint8_t command)
{
    Bytes p(21, 0);
    p[0] = 'P'; p[1] = '2'; p[2] = 'P';
    p[3] = 0x38;
    p[4] = 0x20;
    p[20] = command;
    return p;
}

TEST(hytera_command_type)
{
    auto reg = P2pPacket(P2P_REGISTRATION);
    CHECK(P2pCommandType(reg.data(), reg.size()) == std::optional<uint8_t>(P2P_REGISTRATION));
    const uint8_t one[] = {0};
    CHECK(!P2pCommandType(one, 1));
}

TEST(hytera_registration_accept)
{
    auto req = P2pPacket(P2P_REGISTRATION);
    auto reply = BuildRegistrationReply(req.data(), req.size());
    CHECK(reply.has_value());
    CHECK_EQ(reply->size(), 22u);
    CHECK_EQ((*reply)[3], 0x38);
    CHECK_EQ((*reply)[4], 0x21);
    CHECK_EQ(Bytes(reply->begin() + 13, reply->begin() + 16), (Bytes{0x01, 0x01, 0x5a}));
    CHECK_EQ(reply->back(), 0x01);
}

TEST(hytera_dmr_startup_and_redirect)
{
    auto req = P2pPacket(P2P_DMR_STARTUP);
    auto accept = BuildStartupReply(req.data(), req.size());
    CHECK(accept.has_value());
    auto redirect = BuildServiceRedirect(*accept, 50001);
    CHECK(redirect.has_value());
    const Bytes &r = *redirect;
    CHECK_EQ((*accept)[4], 0x21);
    CHECK_EQ(Bytes(accept->begin() + 13, accept->begin() + 16), (Bytes{0x01, 0x01, 0x5a}));
    CHECK_EQ(r[3], 0x50);
    CHECK_EQ(r[4], 0x0b);
    CHECK_EQ(Bytes(r.begin() + 12, r.begin() + 16), (Bytes{0x42, 0xff, 0x01, 0x00}));
    CHECK_EQ(Bytes(r.end() - 4, r.end() - 2), (Bytes{0xff, 0x01}));
    CHECK_EQ(unsigned(r[r.size() - 2]) | unsigned(r[r.size() - 1]) << 8, 50001u);
}

TEST(hytera_a90203_registration_matches_ipsc2_capture)
{
    // capture from RYSEN tests/test_hytera_phase1.py (4af599c), unchanged
    auto request = FromHex("50325038010000001400000001ff11420000000010000000");
    auto expected = FromHex("5032503802000000140000000101015a000000001000000001");
    auto reply = BuildRegistrationReply(request.data(), request.size());
    CHECK(reply.has_value());
    CHECK_EQ(*reply, expected);
}

TEST(hytera_a90203_dmr_redirect_matches_ipsc2_capture)
{
    // capture from RYSEN tests/test_hytera_phase1.py (4af599c), unchanged
    auto request = FromHex("503250380100000014000000020111020000000011000000");
    auto accept = BuildStartupReply(request.data(), request.size());
    CHECK(accept.has_value());
    auto expected = FromHex("503250500b0000001400000042ff01000000000011000000ff0136f2");
    auto redirect = BuildServiceRedirect(*accept, 62006);
    CHECK(redirect.has_value());
    CHECK_EQ(*redirect, expected);
}

TEST(hytera_short_p2p_replies_are_rejected)
{
    Bytes p(20, 0);
    CHECK(!BuildRegistrationReply(p.data(), p.size()));
    CHECK(!BuildStartupReply(p.data(), p.size()));
    CHECK(!BuildServiceRedirect(Bytes(16, 0), 50001));
    CHECK(!BuildPingReply(p.data(), 14));
}

TEST(hytera_ping_accept)
{
    Bytes ping = {'Z', 'Z', 'Z', 'Z', 0x0a, 0x00, 0x00, 0x00, 0x14};
    ping.resize(20, 0);
    CHECK(IsP2pPing(ping.data(), ping.size()));
    CHECK(!IsP2pAck(ping.data(), ping.size()));
    auto reply = BuildPingReply(ping.data(), ping.size());
    CHECK(reply.has_value());
    CHECK_EQ((*reply)[12], 0xff);
    CHECK_EQ((*reply)[14], 0x01);

    Bytes ack = {'Z', 'Z', 'Z', 'Z', 0x0c, 0x00, 0x00, 0x00, 0x14};
    CHECK(IsP2pAck(ack.data(), ack.size()));
    CHECK(!IsP2pPing(ack.data(), ack.size()));
}

TEST(hytera_expected_second_registration_preserves_negotiated_session)
{
    const uint32_t host = (203u << 24) | (0u << 16) | (113u << 8) | 9u;   // 203.0.113.9
    CHECK(IsExpectedServiceFollowupRegistration(true, host, host, 100.0, 105.0));
    CHECK(!IsExpectedServiceFollowupRegistration(true, host, host, std::nullopt, 105.0));
    CHECK(!IsExpectedServiceFollowupRegistration(true, host, host, 100.0, 111.0));
    CHECK(!IsExpectedServiceFollowupRegistration(false, host, host, 100.0, 105.0));
    CHECK(!IsExpectedServiceFollowupRegistration(true, std::nullopt, host, 100.0, 105.0));
    CHECK(!IsExpectedServiceFollowupRegistration(true, host + 1, host, 100.0, 105.0));
}

TEST(hytera_timeslot_and_ids)
{
    Bytes packet(72, 0);
    packet[16] = TIMESLOT_2[0]; packet[17] = TIMESLOT_2[1];
    const uint32_t dst = 9002u << 8, src = 1234567u << 8;
    for (int i = 0; i < 4; i++)
    {
        packet[63 + i] = uint8_t(dst >> (8 * i));
        packet[67 + i] = uint8_t(src >> (8 * i));
    }
    CHECK(MediaTimeslot(packet.data(), packet.size()) == std::optional<uint8_t>(2));
    auto ids = MediaRadioIds(packet.data(), packet.size());
    CHECK(ids.has_value());
    CHECK_EQ(ids->first, 1234567u);
    CHECK_EQ(ids->second, 9002u);
}

TEST(hytera_short_media_packet_is_rejected)
{
    Bytes p(20, 0);
    CHECK(!MediaTimeslot(p.data(), p.size()));
    CHECK(!MediaRadioIds(p.data(), p.size()));
    CHECK(!MediaSlotType(p.data(), p.size()));
    CHECK(!MediaCallType(p.data(), p.size()));
}

TEST(hytera_hr1065_hmtp_envelopes_carry_the_standard_media_body)
{
    // captures from RYSEN tests/test_hytera_phase1.py (4af599c), the IPv4 address replaced by 192.0.2.1
    auto plain = FromHex(
        "484d5450bebebebe52000000a100050101000000111111115555000040985304"
        "3e000802e813e00c01d45d9457ff5dd7d8f5305560063042a01e80140607000"
        "cb0f301000604000015000000");
    auto routed = FromHex(
        "484d545050325031c000020150c3bebebebef2020000a1000501020000002222"
        "aaaa555500004098c81cf871417d29203afd71bca52d30607102a5b633707d41"
        "bf5a0307dc5d582c00d7a0f40100100400001e000000");

    // values from the captures in this test, RYSEN tests/test_hytera_phase1.py
    // test_hr1065_hmtp_envelopes_carry_the_standard_media_body (4af599c)
    auto plainBody = UnwrapHmtpMedia(plain.data(), plain.size());
    auto routedBody = UnwrapHmtpMedia(routed.data(), routed.size());
    CHECK(plainBody.has_value());
    CHECK(routedBody.has_value());
    CHECK_EQ(plainBody->size(), 72u);
    CHECK(MediaTimeslot(plainBody->data(), plainBody->size()) == std::optional<uint8_t>(1));
    auto pid = MediaRadioIds(plainBody->data(), plainBody->size());
    CHECK(pid.has_value());
    CHECK_EQ(pid->first, 21u);
    CHECK_EQ(pid->second, 1030u);
    CHECK_EQ(routedBody->size(), 72u);
    CHECK(MediaTimeslot(routedBody->data(), routedBody->size()) == std::optional<uint8_t>(2));
    auto rid = MediaRadioIds(routedBody->data(), routedBody->size());
    CHECK(rid.has_value());
    CHECK_EQ(rid->first, 30u);
    CHECK_EQ(rid->second, 1040u);

    auto wrapped = WrapHmtpMedia(*routedBody);
    CHECK(wrapped.has_value());
    Bytes want = {'H', 'M', 'T', 'P'};
    want.insert(want.end(), routedBody->begin(), routedBody->end());
    CHECK_EQ(*wrapped, want);

    Bytes bad = {'H', 'M', 'T', 'P'};
    bad.resize(4 + 71, 0);
    CHECK(!UnwrapHmtpMedia(bad.data(), bad.size()));
    CHECK(!WrapHmtpMedia(Bytes(71, 0)));
}

TEST(hytera_p2p1_routed_envelope_carries_standard_media)
{
    auto lines = ReadHexLines("tests/vectors/hytera/hr1065_hmtp.hex");
    CHECK(lines.size() >= 2);
    if (lines.size() < 2) return;
    const Bytes &line = lines[lines.size() - 2];
    auto body = UnwrapHmtpMedia(line.data(), line.size());
    CHECK(body.has_value());
    if (!body) return;
    CHECK_EQ(body->size(), 72u);
    // value from the capture hr1065_hmtp.hex, RYSEN tests/fixtures/hytera (4af599c)
    CHECK_EQ(Bytes(body->begin() + 16, body->begin() + 18), (Bytes{0x22, 0x22}));
    CHECK_EQ(Bytes(body->begin() + 18, body->begin() + 20), (Bytes{0xaa, 0xaa}));
    CHECK(MediaSlotType(body->data(), body->size()) == std::optional<uint16_t>(0xAAAA));
}

TEST(hytera_ts1_normal_call_capture_has_complete_native_cycle)
{
    auto packets = ReadHexLines("tests/vectors/hytera/normal_ts1.hex");
    // values from the capture normal_ts1.hex, RYSEN tests/fixtures/hytera (4af599c)
    CHECK_EQ(packets.size(), 8u);
    if (packets.size() != 8) return;
    const uint16_t slots[] = {0x1111, 0x7777, 0x8888, 0x9999, 0xAAAA, 0xBBBB, 0xCCCC, 0x2222};
    const uint32_t seqs[] = {0x1c, 0x1f, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25};
    for (size_t i = 0; i < packets.size(); i++)
    {
        const Bytes &p = packets[i];
        CHECK_EQ(p.size(), 72u);
        CHECK(MediaSlotType(p.data(), p.size()) == std::optional<uint16_t>(slots[i]));
        CHECK_EQ(uint32_t(p[4]) | uint32_t(p[5]) << 8 | uint32_t(p[6]) << 16 | uint32_t(p[7]) << 24, seqs[i]);
        CHECK(MediaCallType(p.data(), p.size()) == std::optional<uint8_t>(CALL_GROUP));
        auto ids = MediaRadioIds(p.data(), p.size());
        CHECK(ids.has_value());
        CHECK_EQ(ids->second, 235u);
    }
    CHECK_EQ(packets[0][8] & 0x3f, 0x01);
    CHECK_EQ(packets.back()[8] & 0x3f, 0x03);
}

TEST(hytera_data_slots)
{
    CHECK(IsDataSlot(0x3333));
    CHECK(IsDataSlot(0x4444));
    CHECK(IsDataSlot(0x5555));
    CHECK(IsDataSlot(0x6666));
    CHECK(!IsDataSlot(0x7777));
    CHECK(!IsDataSlot(0x1111));
}

TEST(hytera_voice_slot_dtype)
{
    CHECK(VoiceSlotDtype(SLOT_VOICE_A) == std::optional<uint8_t>(0));
    CHECK(VoiceSlotDtype(SLOT_VOICE_F) == std::optional<uint8_t>(5));
    CHECK(!VoiceSlotDtype(SLOT_VOICE_LC_HEADER));
    CHECK(DataSlotDtype(SLOT_DATA_BLOCK) == std::optional<uint8_t>(7));
    CHECK(!DataSlotDtype(SLOT_VOICE_A));
}

TEST(hytera_rdac_repeater_id_le24)
{
    Bytes p = {0x7e, 0x04, 0x00, 0x00};
    p.resize(24, 0);
    p[18] = 123456 & 0xff; p[19] = (123456 >> 8) & 0xff; p[20] = (123456 >> 16) & 0xff;
    auto id = RdacRepeaterId(p.data(), p.size());
    CHECK(id == std::optional<uint32_t>(123456));
    CHECK(!RdacRepeaterId(p.data(), 20));        // too short for the ID

    Bytes zero = p;
    zero[18] = zero[19] = zero[20] = 0;
    CHECK(!RdacRepeaterId(zero.data(), zero.size()));

    Bytes wrong = p;
    wrong[3] = 0x10;
    CHECK(!RdacRepeaterId(wrong.data(), wrong.size()));
}

TEST(hytera_service_ports)
{
    CHECK_EQ(HyteraServicePort(50000, 0, EHyteraSocket::P2P), 50000);
    CHECK_EQ(HyteraServicePort(50000, 0, EHyteraSocket::DMR), 50001);
    CHECK_EQ(HyteraServicePort(50000, 0, EHyteraSocket::RDAC), 50002);
    CHECK_EQ(HyteraServicePort(50000, 1, EHyteraSocket::DMR), 50003);
}
