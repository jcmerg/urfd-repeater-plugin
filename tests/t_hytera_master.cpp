// Hytera master state machine tests: sessions, port pairs, registration, redirect, RDAC identity, watchdog,
// media both ways, HMTP and live RSSI.
//
// Ports of RYSEN tests/test_hytera_phase1.py, tests/test_hytera_proxy.py and tests/test_hytera_inbound.py
// (RYSEN 4af599c, GPLv3), Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>, for many repeaters on
// one master.
//
// Not ported: the SMS tests on joined streams (obp_sms_*, hotspot_sms_*),
// midstream_join_replaces_stale_queue_and_buffers_three_bursts, trace_skips_voice_hex_and_logs_sms, the
// proxy-control and selfcare tests, and the isolate and explicit-triple tests of test_hytera_proxy.py.
#include "tests/check.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "core/Bptc.h"
#include "core/ColourCode.h"
#include "core/Dmrd.h"
#include "hytera/HyteraData.h"
#include "hytera/HyteraVoice.h"
#include "hytera/HyteraConst.h"
#include "hytera/HyteraMaster.h"
#include "hytera/HyteraRdac.h"
#include "hytera/HyteraWire.h"
#include "tests/hex.h"
#include "tests/hytera_media_fixture.h"
#include "tests/hytera_rdac_fixture.h"

using namespace RPT_NS;

namespace
{
constexpr uint32_t Ip(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    return uint32_t(a) << 24 | uint32_t(b) << 16 | uint32_t(c) << 8 | d;
}

const uint32_t IP_A = Ip(198, 51, 100, 7), IP_B = Ip(198, 51, 100, 8), IP_C = Ip(203, 0, 113, 9);
const uint32_t STRANGER = Ip(192, 0, 2, 99);
const uint32_t RPT_A = 123456, RPT_B = 123457, RPT_C = 123458;

struct SSent { EHyteraSocket s; unsigned pair; SAddr to; Bytes pkt; Clock t; };
struct SIn { uint32_t peerId; SDmrd d; };
struct SReg { uint32_t id; bool isNew; std::string callsign; SAddr client; };
struct SRemoved { uint32_t id; std::string why; };

struct CFake : CHyteraMasterEvents
{
    std::vector<SSent> sent;
    std::vector<SReg> regs;
    std::vector<SRemoved> removed;
    std::vector<std::string> debug, info;
    std::vector<SIn> in;
    Clock now = 0;   // the time of the call into the master, for the send times
    void Send(EHyteraSocket s, unsigned pair, const SAddr &to, const Bytes &p) override
    {
        sent.push_back({s, pair, to, p, now});
    }
    void Registered(const SHyteraSession &s, bool isNew) override
    {
        regs.push_back({s.peerId, isNew, s.rdacState ? s.rdacState->Meta().callsign : std::string(), s.clientAddr});
    }
    void Removed(uint32_t id, const char *why) override { removed.push_back({id, why}); }
    std::vector<std::pair<uint32_t, std::string>> cut;
    void MessageCut(uint32_t stream, const char *why) override { cut.push_back({stream, why}); }
    bool takesData = false;   // [Private] of urfd
    bool DmrdIn(const SHyteraSession &s, const SDmrd &d) override
    {
        if (!takesData && IsDataDmrd(d))
            return false;
        in.push_back({s.peerId, d});
        return true;
    }
    void Debug(const std::string &s) override { debug.push_back(s); }
    void Info(const std::string &s) override { info.push_back(s); }
};

SHyteraMasterConfig Cfg()
{
    SHyteraMasterConfig c;
    c.p2pPort = 50000;
    c.maxRepeaters = 2;
    c.keepaliveTimeout = 60;
    return c;
}

// the 21-byte P2P command of the RYSEN tests (p2p_packet)
Bytes P2p(uint8_t command)
{
    Bytes b(21, 0);
    b[0] = 'P'; b[1] = '2'; b[2] = 'P';
    b[3] = 0x38;
    b[4] = 0x20;
    b[20] = command;
    return b;
}

// the ping of RYSEN test_registered_ping_refreshes_hytera_selfcare
Bytes Ping()
{
    Bytes b = {'Z', 'Z', 'Z', 'Z', 0x0a, 0x00, 0x00, 0x00, 0x14};
    b.resize(20, 0);
    return b;
}

const Bytes KEEPALIVE = {0x00};
const Bytes STEP0(RDAC_STEP0_REQUEST.begin(), RDAC_STEP0_REQUEST.end());

void Feed(CHyteraMaster &m, EHyteraSocket s, unsigned pair, const Bytes &p, SAddr from, Clock now)
{
    m.Datagram(s, pair, p.data(), p.size(), from, now);
}

void Reg(CHyteraMaster &m, SAddr from, Clock now = 0) { Feed(m, EHyteraSocket::P2P, 0, P2p(P2P_REGISTRATION), from, now); }

// the RDAC exchange of a repeater on pair "pair" from ip:62007, responses [first, count) (all by default)
void RunRdac(CHyteraMaster &m, uint32_t ip, unsigned pair, Clock now = 0, uint32_t id = RPT_A,
             const std::string &callsign = "Q0APA", size_t count = 13, size_t first = 0)
{
    const auto responses = RdacExchangeResponses(id, callsign);
    for (size_t i = first; i < responses.size() && i < count; i++)
        Feed(m, EHyteraSocket::RDAC, pair, responses[i], {ip, 62007}, now);
}

const SHyteraSession *Sess(const CHyteraMaster &m, uint32_t ip)
{
    for (const SHyteraSession *s : m.Sessions())
        if (s->ip == ip)
            return s;
    return nullptr;
}

uint16_t RedirectPort(const Bytes &b) { return b.size() < 2 ? 0 : uint16_t(b[b.size() - 2] | b[b.size() - 1] << 8); }
}   // namespace

TEST(registration_reply_to_sender)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    const SAddr a{IP_A, 62004};
    Reg(m, a);
    const Bytes reg = P2p(P2P_REGISTRATION);
    CHECK_EQ(ev.sent.size(), size_t(1));
    if (ev.sent.size() == 1)
    {
        CHECK(ev.sent[0].s == EHyteraSocket::P2P);
        CHECK(ev.sent[0].to == a);
        CHECK_EQ(ev.sent[0].pkt, *BuildRegistrationReply(reg.data(), reg.size()));
    }
    CHECK_EQ(m.Sessions().size(), size_t(1));
    if (const SHyteraSession *s = Sess(m, IP_A))
    {
        CHECK_EQ(s->pair, 0u);
        CHECK_EQ(s->peerId, 0u);
        CHECK(!s->announced);
        CHECK(s->p2p == a);
    }
    CHECK(ev.regs.empty());
}

TEST(non_registration_cannot_allocate_a_slot)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    const SAddr a{IP_A, 62004};
    Feed(m, EHyteraSocket::P2P, 0, P2p(P2P_DMR_STARTUP), a, 0);
    CHECK_EQ(ev.sent.size(), size_t(1));
    if (ev.sent.size() == 1)
    {
        CHECK(ev.sent[0].to == a);
        CHECK_EQ(ev.sent[0].pkt, KEEPALIVE);
    }
    CHECK(m.Sessions().empty());
}

TEST(service_negotiation_replies_to_registered_p2p_port)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    const SAddr a{IP_A, 62004};
    Reg(m, a);
    ev.sent.clear();
    const Bytes dmr = P2p(P2P_DMR_STARTUP);
    Feed(m, EHyteraSocket::P2P, 0, dmr, {IP_A, 62006}, 1);
    CHECK_EQ(ev.sent.size(), size_t(2));
    if (ev.sent.size() == 2)
    {
        const Bytes startup = *BuildStartupReply(dmr.data(), dmr.size());
        CHECK(ev.sent[0].to == a);
        CHECK(ev.sent[1].to == a);
        CHECK_EQ(ev.sent[0].pkt, startup);
        CHECK_EQ(ev.sent[1].pkt, *BuildServiceRedirect(startup, 50001));
        CHECK_EQ(RedirectPort(ev.sent[1].pkt), 50001);
    }
    ev.sent.clear();
    Feed(m, EHyteraSocket::P2P, 0, P2p(P2P_RDAC_STARTUP), {IP_A, 62007}, 1);
    CHECK_EQ(ev.sent.size(), size_t(2));
    if (ev.sent.size() == 2)
    {
        CHECK(ev.sent[1].to == a);
        CHECK_EQ(RedirectPort(ev.sent[1].pkt), 50002);
    }
    if (const SHyteraSession *s = Sess(m, IP_A))
    {
        CHECK(s->p2p == a);
        CHECK(s->negotiatedAt.has_value());
    }
}

TEST(second_repeater_gets_next_pair)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    Reg(m, {IP_A, 62004});
    Reg(m, {IP_B, 62004});
    if (const SHyteraSession *s = Sess(m, IP_B))
        CHECK_EQ(s->pair, 1u);
    else
        CHECK(false);
    ev.sent.clear();
    Feed(m, EHyteraSocket::P2P, 0, P2p(P2P_DMR_STARTUP), {IP_B, 62006}, 1);
    Feed(m, EHyteraSocket::P2P, 0, P2p(P2P_RDAC_STARTUP), {IP_B, 62007}, 1);
    CHECK_EQ(ev.sent.size(), size_t(4));
    if (ev.sent.size() == 4)
    {
        CHECK_EQ(RedirectPort(ev.sent[1].pkt), 50003);
        CHECK_EQ(RedirectPort(ev.sent[3].pkt), 50004);
        CHECK_EQ(ev.sent[1].pair, 1u);
    }
}

TEST(ping_reply_and_endpoint)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    Reg(m, {IP_A, 62004});
    ev.sent.clear();
    const Bytes ping = Ping();
    const SAddr from{IP_A, 62010};
    Feed(m, EHyteraSocket::P2P, 0, ping, from, 1);
    CHECK_EQ(ev.sent.size(), size_t(1));
    if (ev.sent.size() == 1)
    {
        CHECK(ev.sent[0].to == from);
        CHECK_EQ(ev.sent[0].pkt, *BuildPingReply(ping.data(), ping.size()));
    }
    if (const SHyteraSession *s = Sess(m, IP_A))
        CHECK_EQ(s->p2p.port, 62010);
    ev.sent.clear();
    Feed(m, EHyteraSocket::P2P, 0, ping, {IP_B, 62004}, 1);
    CHECK_EQ(ev.sent.size(), size_t(1));
    if (ev.sent.size() == 1)
        CHECK_EQ(ev.sent[0].pkt, KEEPALIVE);
}

TEST(one_byte_keepalive_acknowledged_on_service_socket)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    Reg(m, {IP_A, 62004});
    ev.sent.clear();
    const SAddr from{IP_A, 62006};
    Feed(m, EHyteraSocket::DMR, 0, KEEPALIVE, from, 1);
    CHECK_EQ(ev.sent.size(), size_t(1));
    if (ev.sent.size() == 1)
    {
        CHECK(ev.sent[0].s == EHyteraSocket::DMR);
        CHECK_EQ(ev.sent[0].pair, 0u);
        CHECK(ev.sent[0].to == from);
        CHECK_EQ(ev.sent[0].pkt, Bytes{0x41});
    }
    if (const SHyteraSession *s = Sess(m, IP_A))
        CHECK(s->dmr && *s->dmr == from);
    ev.sent.clear();
    // deviation from hytera_master.py _HyteraServiceProtocol: a stranger, or a pair nobody owns, gets nothing
    Feed(m, EHyteraSocket::DMR, 0, KEEPALIVE, {STRANGER, 62006}, 2);
    Feed(m, EHyteraSocket::DMR, 1, KEEPALIVE, from, 2);
    CHECK(ev.sent.empty());
}

TEST(rdac_identity_binds_session_and_announces)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    Reg(m, {IP_A, 62004});
    RunRdac(m, IP_A, 0);
    CHECK_EQ(ev.regs.size(), size_t(1));
    if (ev.regs.size() == 1)
    {
        CHECK_EQ(ev.regs[0].id, RPT_A);
        CHECK(ev.regs[0].callsign == "Q0APA");
        CHECK(ev.regs[0].isNew);
        CHECK(ev.regs[0].client == (SAddr{IP_A, 62004}));
    }
    if (const SHyteraSession *s = Sess(m, IP_A))
    {
        CHECK_EQ(s->peerId, RPT_A);
        CHECK(s->announced);
        CHECK(s->rdac && *s->rdac == (SAddr{IP_A, 62007}));
    }
}

TEST(registered_after_identity_wait)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    Reg(m, {IP_A, 62004}, 100);
    RunRdac(m, IP_A, 0, 100, RPT_A, "Q0APA", 4);   // up to the ID, then the repeater goes quiet
    if (const SHyteraSession *s = Sess(m, IP_A))
        CHECK_EQ(s->peerId, RPT_A);
    m.Maintenance(109.9);
    CHECK(ev.regs.empty());
    m.Maintenance(110.0);
    CHECK_EQ(ev.regs.size(), size_t(1));
    if (ev.regs.size() == 1)
    {
        CHECK_EQ(ev.regs[0].id, RPT_A);
        CHECK(ev.regs[0].callsign.empty());
    }
    m.Maintenance(125.0);
    CHECK_EQ(ev.regs.size(), size_t(1));
}

TEST(later_rdac_id_does_not_rebind)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    Reg(m, {IP_A, 62004});
    RunRdac(m, IP_A, 0);
    Feed(m, EHyteraSocket::RDAC, 0, RdacIdPacket(RPT_B), {IP_A, 62007}, 1);
    if (const SHyteraSession *s = Sess(m, IP_A))
        CHECK_EQ(s->peerId, RPT_A);
    CHECK_EQ(ev.regs.size(), size_t(1));
    CHECK(ev.removed.empty());
}

TEST(duplicate_id_refused)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    Reg(m, {IP_A, 62004});
    RunRdac(m, IP_A, 0);
    Reg(m, {IP_B, 62004});
    RunRdac(m, IP_B, 1);
    CHECK(!Sess(m, IP_B));
    CHECK_EQ(m.Sessions().size(), size_t(1));
    if (const SHyteraSession *s = Sess(m, IP_A))
    {
        CHECK_EQ(s->peerId, RPT_A);
        CHECK(s->announced);
    }
    CHECK_EQ(ev.regs.size(), size_t(1));
    CHECK(ev.removed.empty());
}

TEST(allowed_ids_and_ips)
{
    CFake ev;
    SHyteraMasterConfig c = Cfg();
    c.allowedIps = {IP_A};
    c.allowedIds = {RPT_B};
    CHyteraMaster m(c, ev);
    Reg(m, {IP_B, 62004});
    CHECK(ev.sent.empty());
    CHECK(m.Sessions().empty());

    Reg(m, {IP_A, 62004});
    RunRdac(m, IP_A, 0, 0, RPT_A);
    CHECK(m.Sessions().empty());
    CHECK(ev.regs.empty());

    Reg(m, {IP_A, 62004}, 1);
    RunRdac(m, IP_A, 0, 1, RPT_B);
    CHECK_EQ(ev.regs.size(), size_t(1));
    if (ev.regs.size() == 1)
        CHECK_EQ(ev.regs[0].id, RPT_B);
}

TEST(configured_identity_mismatch_refused)
{
    CFake ev;
    SHyteraMasterConfig c = Cfg();
    c.identities[IP_C] = SHyteraIdentity{RPT_B, false, true, {}};
    CHyteraMaster m(c, ev);
    Reg(m, {IP_C, 62004});
    if (const SHyteraSession *s = Sess(m, IP_C))
    {
        CHECK(s->configured);
        CHECK_EQ(s->peerId, RPT_B);
        CHECK(s->rdacState != nullptr);
    }
    RunRdac(m, IP_C, 0, 0, RPT_C);
    CHECK(!Sess(m, IP_C));

    // an unconfigured repeater that reports an ID configured for another IP
    Reg(m, {IP_A, 62004}, 1);
    RunRdac(m, IP_A, 0, 1, RPT_B);
    CHECK(!Sess(m, IP_A));
    CHECK(ev.regs.empty());

    // the configured repeater reporting its own ID is announced on its identity
    Reg(m, {IP_C, 62004}, 2);
    RunRdac(m, IP_C, 0, 2, RPT_B);
    CHECK_EQ(ev.regs.size(), size_t(1));
    if (ev.regs.size() == 1)
    {
        CHECK_EQ(ev.regs[0].id, RPT_B);
        CHECK(ev.regs[0].callsign == "Q0APA");
    }
}

TEST(configured_hmtp_uses_and_refreshes_registration_endpoint)
{
    CFake ev;
    SHyteraMasterConfig c = Cfg();
    c.identities[IP_C] = SHyteraIdentity{RPT_B, true, true, {}};
    CHyteraMaster m(c, ev);
    Reg(m, {IP_C, 50000}, 0);
    CHECK_EQ(ev.regs.size(), size_t(1));
    if (ev.regs.size() == 1)
    {
        CHECK_EQ(ev.regs[0].id, RPT_B);
        CHECK(ev.regs[0].isNew);
    }
    if (const SHyteraSession *s = Sess(m, IP_C))
    {
        CHECK(s->hmtpMode);
        CHECK(!s->rdacOn);
        CHECK(s->rdacState == nullptr);
        CHECK(s->hmtp && *s->hmtp == (SAddr{IP_C, 50000}));
    }
    // the follow-up registration after a negotiation moves the HMTP endpoint along
    Feed(m, EHyteraSocket::P2P, 0, P2p(P2P_DMR_STARTUP), {IP_C, 50001}, 1);
    Reg(m, {IP_C, 51000}, 2);
    if (const SHyteraSession *s = Sess(m, IP_C))
    {
        CHECK(s->hmtp && *s->hmtp == (SAddr{IP_C, 51000}));
        CHECK(s->p2p == (SAddr{IP_C, 51000}));
        CHECK(s->clientAddr == (SAddr{IP_C, 50000}));
    }
    CHECK_EQ(ev.regs.size(), size_t(1));
    CHECK(ev.removed.empty());
}

TEST(reregistration_resets_stale_service_state)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    Reg(m, {IP_A, 62004});
    Feed(m, EHyteraSocket::DMR, 0, KEEPALIVE, {IP_A, 62006}, 0);
    RunRdac(m, IP_A, 0);
    if (const SHyteraSession *s = Sess(m, IP_A))
    {
        CHECK(s->dmr && s->rdac);
        CHECK(s->rdacState && !s->rdacState->Meta().callsign.empty());
    }
    Reg(m, {IP_A, 63004}, 30);
    CHECK_EQ(ev.removed.size(), size_t(1));
    if (ev.removed.size() == 1)
    {
        CHECK_EQ(ev.removed[0].id, RPT_A);
        CHECK(ev.removed[0].why == "re-registered");
    }
    if (const SHyteraSession *s = Sess(m, IP_A))
    {
        CHECK(!s->dmr);
        CHECK(!s->rdac);
        CHECK(!s->hmtp);
        CHECK(!s->hmtpLearned);
        CHECK_EQ(s->peerId, 0u);
        CHECK(!s->announced);
        CHECK_EQ(s->pair, 0u);
        CHECK(s->p2p == (SAddr{IP_A, 63004}));
        CHECK(s->rdacState != nullptr);
        if (s->rdacState)
        {
            CHECK_EQ(s->rdacState->Step(), 0);
            CHECK(s->rdacState->Meta().callsign.empty());
            CHECK(s->rdacState->Meta().firmware.empty());
            CHECK(!s->rdacState->Meta().channel);
        }
    }
    else
        CHECK(false);

    // the same repeater identifies again: a new client for the host, which was told the old one is gone
    RunRdac(m, IP_A, 0, 31);
    CHECK_EQ(ev.regs.size(), size_t(2));
    if (ev.regs.size() == 2)
    {
        CHECK_EQ(ev.regs[1].id, RPT_A);
        CHECK(ev.regs[1].isNew);
        CHECK(ev.regs[1].client == (SAddr{IP_A, 63004}));
    }
}

TEST(configured_reregistration_announces_new)
{
    CFake ev;
    SHyteraMasterConfig c = Cfg();
    c.identities[IP_C] = SHyteraIdentity{RPT_B, true, true, {}};
    CHyteraMaster m(c, ev);
    Reg(m, {IP_C, 50000}, 0);
    Reg(m, {IP_C, 51000}, 30);   // no negotiation before it: a reset
    CHECK_EQ(ev.removed.size(), size_t(1));
    if (ev.removed.size() == 1)
        CHECK(ev.removed[0].why == "re-registered");
    CHECK_EQ(ev.regs.size(), size_t(2));
    if (ev.regs.size() == 2)
    {
        CHECK_EQ(ev.regs[1].id, RPT_B);
        CHECK(ev.regs[1].isNew);
        CHECK(ev.regs[1].client == (SAddr{IP_C, 51000}));
    }
}

TEST(identity_after_wait_reannounces)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    Reg(m, {IP_A, 62004}, 100);
    RunRdac(m, IP_A, 0, 100, RPT_A, "Q0APA", 4);   // up to the ID
    m.Maintenance(110.0);
    Feed(m, EHyteraSocket::P2P, 0, Ping(), {IP_A, 62010}, 111);   // the P2P endpoint moves, the client stays
    RunRdac(m, IP_A, 0, 112, RPT_A, "Q0APA", 13, 4);              // the rest of the exchange
    CHECK_EQ(ev.regs.size(), size_t(2));
    if (ev.regs.size() == 2)
    {
        CHECK(ev.regs[0].callsign.empty());
        CHECK(ev.regs[0].isNew);
        CHECK_EQ(ev.regs[1].id, RPT_A);
        CHECK(!ev.regs[1].isNew);
        CHECK(ev.regs[1].callsign == "Q0APA");
        CHECK(ev.regs[1].client == (SAddr{IP_A, 62004}));
    }
}

TEST(configured_rdac_identity_after_wait_reannounces)
{
    CFake ev;
    SHyteraMasterConfig c = Cfg();
    c.identities[IP_C] = SHyteraIdentity{RPT_B, false, true, {}};
    CHyteraMaster m(c, ev);
    Reg(m, {IP_C, 62004}, 0);
    m.Maintenance(10.0);
    CHECK_EQ(ev.regs.size(), size_t(1));
    RunRdac(m, IP_C, 0, 11, RPT_B);
    CHECK_EQ(ev.regs.size(), size_t(2));
    if (ev.regs.size() == 2)
    {
        CHECK_EQ(ev.regs[1].id, RPT_B);
        CHECK(!ev.regs[1].isNew);
        CHECK(ev.regs[1].callsign == "Q0APA");
    }
    CHECK(ev.removed.empty());
}

TEST(refusal_debug_once_per_source)
{
    CFake ev;
    SHyteraMasterConfig c = Cfg();
    c.allowedIps = {IP_A};
    CHyteraMaster m(c, ev);
    Reg(m, {IP_B, 62004}, 0);
    Reg(m, {IP_B, 62004}, 5);
    CHECK_EQ(ev.debug.size(), size_t(1));
    Reg(m, {IP_A, 62004}, 5);
    Feed(m, EHyteraSocket::DMR, 0, KEEPALIVE, {STRANGER, 62006}, 6);
    Feed(m, EHyteraSocket::DMR, 0, KEEPALIVE, {STRANGER, 62006}, 7);
    CHECK_EQ(ev.debug.size(), size_t(2));
    // a reload may change the allow lists: refusals are logged again
    m.Reconfigure(c);
    Reg(m, {IP_B, 62004}, 8);
    CHECK_EQ(ev.debug.size(), size_t(3));
}

TEST(configured_rdac_stall_restarts)
{
    CFake ev;
    SHyteraMasterConfig c = Cfg();
    c.identities[IP_C] = SHyteraIdentity{RPT_B, false, true, {}};
    CHyteraMaster m(c, ev);
    Reg(m, {IP_C, 62004}, 0);
    ev.sent.clear();
    const SAddr rdac{IP_C, 62007};
    Feed(m, EHyteraSocket::RDAC, 0, KEEPALIVE, rdac, 1);
    CHECK_EQ(ev.sent.size(), size_t(2));
    if (ev.sent.size() == 2)
    {
        CHECK_EQ(ev.sent[0].pkt, Bytes{0x41});
        CHECK(ev.sent[1].s == EHyteraSocket::RDAC);
        CHECK(ev.sent[1].to == rdac);
        CHECK_EQ(ev.sent[1].pkt, STEP0);
    }
    ev.sent.clear();
    m.Maintenance(9.9);
    Feed(m, EHyteraSocket::RDAC, 0, KEEPALIVE, rdac, 9.9);
    CHECK_EQ(ev.sent.size(), size_t(1));   // only 41: the exchange is in flight
    ev.sent.clear();
    m.Maintenance(10.0);
    Feed(m, EHyteraSocket::RDAC, 0, KEEPALIVE, rdac, 10.0);
    CHECK_EQ(ev.sent.size(), size_t(2));
    if (ev.sent.size() == 2)
        CHECK_EQ(ev.sent[1].pkt, STEP0);
}

TEST(expected_post_redirect_registration_preserves_session)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    const SAddr p2p{IP_A, 62004}, dmr{IP_A, 62006}, rdac{IP_A, 62007};
    Reg(m, p2p);
    Feed(m, EHyteraSocket::DMR, 0, KEEPALIVE, dmr, 0);
    RunRdac(m, IP_A, 0);
    int step = -1;
    if (const SHyteraSession *s = Sess(m, IP_A))
        step = s->rdacState ? s->rdacState->Step() : -1;
    Feed(m, EHyteraSocket::P2P, 0, P2p(P2P_DMR_STARTUP), dmr, 5);
    Reg(m, p2p, 6);
    if (const SHyteraSession *s = Sess(m, IP_A))
    {
        CHECK(s->dmr && *s->dmr == dmr);
        CHECK(s->rdac && *s->rdac == rdac);
        CHECK_EQ(s->peerId, RPT_A);
        CHECK(s->announced);
        CHECK(s->rdacState && s->rdacState->Step() == step);
        CHECK(!s->negotiatedAt);
    }
    else
        CHECK(false);
    CHECK(ev.removed.empty());
    CHECK_EQ(ev.regs.size(), size_t(1));
}

TEST(keepalive_timeout_removes_and_frees_pair)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    Reg(m, {IP_A, 62004});
    RunRdac(m, IP_A, 0);
    m.Maintenance(60.0);
    CHECK(ev.removed.empty());
    m.Maintenance(60.1);
    CHECK_EQ(ev.removed.size(), size_t(1));
    if (ev.removed.size() == 1)
    {
        CHECK_EQ(ev.removed[0].id, RPT_A);
        CHECK(ev.removed[0].why == "timeout");
    }
    CHECK(m.Sessions().empty());
    Reg(m, {IP_B, 62004}, 61);
    if (const SHyteraSession *s = Sess(m, IP_B))
        CHECK_EQ(s->pair, 0u);
    else
        CHECK(false);
}

TEST(pool_exhausted_then_freed_pair_reused)
{
    CFake ev;
    SHyteraMasterConfig c = Cfg();
    c.maxRepeaters = 1;
    CHyteraMaster m(c, ev);
    Reg(m, {IP_A, 62004}, 0);
    ev.sent.clear();
    Reg(m, {IP_B, 62004}, 1);
    Reg(m, {IP_B, 62004}, 2);
    CHECK(ev.sent.empty());
    CHECK_EQ(ev.debug.size(), size_t(1));
    CHECK(!Sess(m, IP_B));
    m.Maintenance(60.1);
    CHECK(!Sess(m, IP_A));
    CHECK(ev.removed.empty());   // never announced
    Reg(m, {IP_B, 62004}, 61);
    CHECK_EQ(ev.sent.size(), size_t(1));
    if (const SHyteraSession *s = Sess(m, IP_B))
        CHECK_EQ(s->pair, 0u);
    else
        CHECK(false);
}

TEST(rdac_exchange_restarts_when_stalled)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    Reg(m, {IP_A, 62004}, 0);
    ev.sent.clear();
    const SAddr rdac{IP_A, 62007};
    Feed(m, EHyteraSocket::RDAC, 0, KEEPALIVE, rdac, 1);
    CHECK_EQ(ev.sent.size(), size_t(2));
    if (ev.sent.size() == 2)
        CHECK_EQ(ev.sent[1].pkt, STEP0);
    ev.sent.clear();
    m.Maintenance(10.0);
    Feed(m, EHyteraSocket::RDAC, 0, KEEPALIVE, rdac, 10.0);
    CHECK_EQ(ev.sent.size(), size_t(2));
    if (ev.sent.size() == 2)
        CHECK_EQ(ev.sent[1].pkt, STEP0);
    // once per wait period: not again before 20 s
    ev.sent.clear();
    m.Maintenance(19.9);
    Feed(m, EHyteraSocket::RDAC, 0, KEEPALIVE, rdac, 19.9);
    CHECK_EQ(ev.sent.size(), size_t(1));
}

TEST(next_deadline_covers_rdac_wait_and_watchdog)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    CHECK(std::isinf(m.NextDeadline()));
    Reg(m, {IP_A, 62004}, 0);
    CHECK(m.NextDeadline() == IDENTITY_WAIT_S);
    RunRdac(m, IP_A, 0, 1);
    CHECK(m.NextDeadline() == 61.0);
}

TEST(drop_and_reconfigure)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    Reg(m, {IP_A, 62004});
    RunRdac(m, IP_A, 0);
    CHECK(m.Drop(RPT_A, "dropped"));
    CHECK(!m.Drop(RPT_A, "dropped"));
    CHECK(m.Sessions().empty());
    CHECK_EQ(ev.removed.size(), size_t(1));
    if (ev.removed.size() == 1)
        CHECK(ev.removed[0].why == "dropped");

    ev.removed.clear();
    Reg(m, {IP_A, 62004}, 1);
    RunRdac(m, IP_A, 0, 1);
    SHyteraMasterConfig c = Cfg();
    c.allowedIds = {1};
    m.Reconfigure(c);
    CHECK(m.Sessions().empty());
    CHECK_EQ(ev.removed.size(), size_t(1));
    if (ev.removed.size() == 1)
        CHECK(ev.removed[0].why == "not allowed");

    ev.removed.clear();
    m.Reconfigure(Cfg());
    Reg(m, {IP_A, 62004}, 2);
    RunRdac(m, IP_A, 0, 2);
    Reg(m, {IP_B, 62004}, 2);
    c = Cfg();
    c.identities[IP_A] = SHyteraIdentity{RPT_A, false, true, {}};
    m.Reconfigure(c);
    CHECK(!Sess(m, IP_A));
    CHECK(Sess(m, IP_B) != nullptr);
    CHECK_EQ(ev.removed.size(), size_t(1));
    if (ev.removed.size() == 1)
    {
        CHECK_EQ(ev.removed[0].id, RPT_A);
        CHECK(ev.removed[0].why == "reconfigured");
    }
}

// ---- media ----

namespace
{
const SAddr P2P_C{IP_C, 50000}, DMR_C{IP_C, 50001}, RDAC_C{IP_C, 50002};

// IP_C configured as id, its DMR endpoint :50001 and RDAC endpoint :50002 learned by a 00
SHyteraMasterConfig MediaCfg(uint32_t id = RPT_A, bool hmtp = false, bool rdac = false)
{
    SHyteraMasterConfig c = Cfg();
    c.identities[IP_C] = SHyteraIdentity{id, hmtp, rdac, {}};
    return c;
}

void Setup(CHyteraMaster &m, CFake &ev, Clock now = 0)
{
    ev.now = now;
    Reg(m, P2P_C, now);
    Feed(m, EHyteraSocket::DMR, 0, KEEPALIVE, DMR_C, now);
    Feed(m, EHyteraSocket::RDAC, 0, KEEPALIVE, RDAC_C, now);
    ev.sent.clear();
    ev.debug.clear();
}

void Media(CHyteraMaster &m, CFake &ev, const Bytes &b, SAddr from = DMR_C, Clock now = 0, unsigned pair = 0)
{
    ev.now = now;
    Feed(m, EHyteraSocket::DMR, pair, b, from, now);
}

void Out(CHyteraMaster &m, CFake &ev, uint32_t peerId, const SDmrd &d, Clock now)
{
    ev.now = now;
    m.SendDmrd(peerId, d, now);
}

void Tick(CHyteraMaster &m, CFake &ev, Clock now)
{
    ev.now = now;
    m.Maintenance(now);
}

std::vector<SSent> On(const CFake &ev, EHyteraSocket s)
{
    std::vector<SSent> out;
    for (const SSent &x : ev.sent)
        if (x.s == s)
            out.push_back(x);
    return out;
}

uint16_t SlotType(const Bytes &media72) { return media72.size() < 20 ? 0 : uint16_t(media72[18] << 8 | media72[19]); }

size_t Containing(const std::vector<std::string> &lines, const std::string &what)
{
    return size_t(std::count_if(lines.begin(), lines.end(),
                                [&](const std::string &l) { return l.find(what) != std::string::npos; }));
}

Bytes Ts2Header()
{
    Bytes b = FromHex(TS1_HEADER);
    b[MEDIA_TIMESLOT_OFFSET] = 0x22;
    b[MEDIA_TIMESLOT_OFFSET + 1] = 0x22;
    return b;
}
}   // namespace

TEST(registered_dmr_endpoint_dispatches_group_voice)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    Media(m, ev, FromHex(TS1_HEADER));
    CHECK_EQ(ev.in.size(), size_t(1));
    if (ev.in.size() == 1)
    {
        const SDmrd &d = ev.in[0].d;
        CHECK_EQ(ev.in[0].peerId, RPT_A);
        CHECK_EQ(d.rptr, RPT_A);
        // values from the capture TS1_FIXTURES['header'], RYSEN tests/test_hytera_inbound.py (4af599c)
        CHECK_EQ(d.src, 1234567u);
        CHECK_EQ(d.dst, 235u);
        CHECK_EQ(d.seq, 0);
        CHECK_EQ(d.slot, 1);
        CHECK(!d.unit);
    }
}

TEST(registered_dmr_endpoint_dispatches_private_voice)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    Bytes p = FromHex(TS1_HEADER);
    p[MEDIA_CALL_TYPE_OFFSET] = CALL_PRIVATE;
    const uint32_t wire = 9001u << 8;   // little endian, as RYSEN writes (4400 << 8).to_bytes(4, 'little')
    for (int i = 0; i < 4; i++)
        p[MEDIA_DESTINATION_OFFSET + i] = uint8_t(wire >> (8 * i));
    Media(m, ev, p);
    CHECK_EQ(ev.in.size(), size_t(1));
    if (ev.in.size() == 1)
    {
        const SDmrd &d = ev.in[0].d;
        CHECK_EQ(d.rptr, RPT_A);
        CHECK_EQ(d.src, 1234567u);   // value from the capture TS1_FIXTURES['header']
        CHECK_EQ(d.dst, 9001u);
        CHECK_EQ(d.slot, 1);
        CHECK(d.unit);   // a private call goes on to the host, which keeps it for Dial-a-TG control (as IPSC)
    }
}

TEST(unregistered_source_ip_is_rejected)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    Media(m, ev, FromHex(TS1_HEADER), {IP_A, 50001});
    CHECK(ev.in.empty());
    if (const SHyteraSession *s = Sess(m, IP_C))
        CHECK(s->dmr && *s->dmr == DMR_C);
}

TEST(malformed_dmr_does_not_replace_endpoint_or_touch_watchdog)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev, 0);
    Media(m, ev, Bytes{0x01, 0x02, 0x03}, {IP_C, 59999}, 5);
    if (const SHyteraSession *s = Sess(m, IP_C))
    {
        CHECK(s->dmr && *s->dmr == DMR_C);
        CHECK(s->lastSeen == 0);
    }
    else
        CHECK(false);
    CHECK(ev.in.empty());
}

TEST(expected_hytera_sync_is_ignored_without_debug)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    Bytes sync = FromHex(TS1_HEADER);
    sync[MEDIA_SLOT_TYPE_OFFSET] = 0xee;
    sync[MEDIA_SLOT_TYPE_OFFSET + 1] = 0xee;
    Media(m, ev, sync);
    CHECK(ev.in.empty());
    CHECK(ev.debug.empty());
}

TEST(unknown_length_is_logged_and_not_dispatched)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    Media(m, ev, Bytes(103, 0));
    CHECK(ev.in.empty());
    CHECK_EQ(ev.debug.size(), size_t(1));
    CHECK_EQ(Containing(ev.debug, "unknown media: len 103 "), size_t(1));
    CHECK_EQ(Containing(ev.debug, std::string(2 * 103, '0')), size_t(1));
}

TEST(sms_is_dropped_with_debug)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    const auto lines = ReadHexLines("tests/vectors/hytera/sms_private_hello_ts1.hex");
    CHECK_EQ(lines.size(), size_t(10));
    for (const Bytes &b : lines)
        Media(m, ev, b);
    CHECK(ev.in.empty());
    CHECK_EQ(Containing(ev.debug, "data dropped"), lines.size());
    CHECK_EQ(Containing(ev.debug, "unknown media"), size_t(0));
    // the capture's header comment: 1234567 -> 1234568 on TS1, a 3333 preamble first
    CHECK_EQ(Containing(ev.debug, "data dropped: slot 0x3333 ts1 1234567 -> 1234568"), size_t(4));
}

TEST(sms_is_taken_private_and_to_a_group)
{
    CFake ev;
    ev.takesData = true;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    auto lines = ReadHexLines("tests/vectors/hytera/sms_private_hello_ts1.hex");
    for (const Bytes &b : lines)
        Media(m, ev, b);
    CHECK_EQ(ev.in.size(), lines.size());
    CHECK(ev.debug.empty());
    const uint32_t stream = ev.in.empty() ? 0 : ev.in.back().d.streamId;
    ev.in.clear();
    for (Bytes &b : lines)
    {
        b[MEDIA_CALL_TYPE_OFFSET] = CALL_GROUP;
        Media(m, ev, b);
    }
    CHECK_EQ(ev.in.size(), lines.size());
    for (const auto &x : ev.in)
        CHECK(!x.d.unit && x.d.streamId != stream && x.d.streamId == ev.in[0].d.streamId);
    CHECK(ev.debug.empty());
}

TEST(data_in_a_call_leaves_the_call_alone)
{
    CFake ev;
    ev.takesData = true;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    const auto sms = ReadHexLines("tests/vectors/hytera/sms_private_hello_ts1.hex");
    Media(m, ev, FromHex(TS1_HEADER));
    for (const Bytes &b : sms)
        Media(m, ev, b);
    Media(m, ev, FromHex(TS1_A));
    CHECK_EQ(ev.in.size(), sms.size() + 2);
    if (ev.in.size() == sms.size() + 2)
        CHECK_EQ(ev.in.back().d.streamId, ev.in.front().d.streamId);
}

TEST(duplicate_is_silent)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    Media(m, ev, FromHex(TS1_HEADER));
    Media(m, ev, FromHex(TS1_HEADER));
    CHECK_EQ(ev.in.size(), size_t(1));
    CHECK(ev.debug.empty());
}

TEST(configured_registration_sets_voice_peer_id)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(RPT_B), ev);
    Reg(m, P2P_C);
    Feed(m, EHyteraSocket::DMR, 0, KEEPALIVE, DMR_C, 0);
    Media(m, ev, FromHex(TS1_HEADER));
    CHECK_EQ(ev.in.size(), size_t(1));
    if (ev.in.size() == 1)
        CHECK_EQ(ev.in[0].d.rptr, RPT_B);
    CHECK(On(ev, EHyteraSocket::RDAC).empty());
}

TEST(media_before_identity_dropped)
{
    CFake ev;
    CHyteraMaster m(Cfg(), ev);
    Reg(m, {IP_A, 62004});
    Feed(m, EHyteraSocket::DMR, 0, KEEPALIVE, {IP_A, 62006}, 0);
    RunRdac(m, IP_A, 0, 0, RPT_A, "Q0APA", 2);   // RDAC step 2: no ID yet
    ev.debug.clear();
    Media(m, ev, FromHex(TS1_HEADER), {IP_A, 62006});
    Media(m, ev, FromHex(TS1_C), {IP_A, 62006});
    CHECK(ev.in.empty());
    CHECK_EQ(ev.debug.size(), size_t(1));
    // the rest of the exchange: the ID is known, the next over gets through with it
    RunRdac(m, IP_A, 0, 1, RPT_A, "Q0APA", 13, 2);
    Media(m, ev, WithSeq(TS1_HEADER, 0x40), {IP_A, 62006}, 1);
    CHECK_EQ(ev.in.size(), size_t(1));
    if (ev.in.size() == 1)
        CHECK_EQ(ev.in[0].d.rptr, RPT_A);
}

TEST(p2p_hmtp_header_enters_the_media_translator)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(RPT_B, true, false), ev);
    Reg(m, P2P_C);
    const auto lines = ReadHexLines("tests/vectors/hytera/hr1065_hmtp.hex");
    CHECK(!lines.empty());
    if (lines.empty())
        return;
    const SAddr from{IP_C, 62000};
    Feed(m, EHyteraSocket::P2P, 0, lines[0], from, 1);
    if (const SHyteraSession *s = Sess(m, IP_C))
    {
        CHECK(s->hmtp && *s->hmtp == from);
        CHECK(s->hmtpMode);
        CHECK(s->hmtpLearned);
        CHECK(s->p2p == from);
        CHECK(s->lastSeen == 1);
    }
    else
        CHECK(false);
    CHECK_EQ(ev.in.size(), size_t(1));
    if (ev.in.size() == 1)
    {
        // values from the capture hr1065_hmtp.hex, line 1, RYSEN tests/test_hytera_inbound.py (4af599c)
        CHECK_EQ(ev.in[0].d.src, 21u);
        CHECK_EQ(ev.in[0].d.dst, 1030u);
        CHECK_EQ(ev.in[0].d.slot, 1);
        CHECK_EQ(ev.in[0].d.rptr, RPT_B);
    }
}

TEST(unregistered_hmtp_source_is_rejected)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(RPT_B, true, false), ev);
    Reg(m, P2P_C);
    const auto lines = ReadHexLines("tests/vectors/hytera/hr1065_hmtp.hex");
    if (lines.empty())
    {
        CHECK(false);
        return;
    }
    Feed(m, EHyteraSocket::P2P, 0, lines[0], {IP_A, 62000}, 1);
    CHECK(ev.in.empty());
    CHECK(!Sess(m, IP_A));
    if (const SHyteraSession *s = Sess(m, IP_C))
    {
        CHECK(s->hmtp && *s->hmtp == P2P_C);
        CHECK(!s->hmtpLearned);
    }
}

TEST(learned_hmtp_endpoint_survives_followup_registration)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(RPT_B, true, false), ev);
    Reg(m, P2P_C, 0);
    Feed(m, EHyteraSocket::P2P, 0, P2p(P2P_DMR_STARTUP), {IP_C, 50001}, 1);
    const auto lines = ReadHexLines("tests/vectors/hytera/hr1065_hmtp.hex");
    if (lines.empty())
    {
        CHECK(false);
        return;
    }
    Feed(m, EHyteraSocket::P2P, 0, lines[0], {IP_C, 62000}, 2);
    Reg(m, {IP_C, 52000}, 3);   // the follow-up after the negotiation
    if (const SHyteraSession *s = Sess(m, IP_C))
    {
        CHECK(s->p2p == (SAddr{IP_C, 52000}));
        CHECK(s->hmtp && *s->hmtp == (SAddr{IP_C, 62000}));
        CHECK(s->hmtpLearned);
    }
    else
        CHECK(false);
    CHECK(ev.removed.empty());
}

TEST(reregistration_resets_voice_state)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    Media(m, ev, FromHex(TS1_HEADER));
    CHECK_EQ(ev.in.size(), size_t(1));
    Out(m, ev, RPT_A, Dmrd(0x21), 0);
    Out(m, ev, RPT_A, Dmrd(0x10), 0);
    Out(m, ev, RPT_A, Dmrd(0x01), 0);
    if (const SHyteraSession *s = Sess(m, IP_C))
        CHECK_EQ(s->pacer->Queued(1), size_t(2));
    Reg(m, {IP_C, 51000}, 0.05);   // no negotiation before it: a reset
    if (const SHyteraSession *s = Sess(m, IP_C))
    {
        CHECK_EQ(s->pacer->Queued(1), size_t(0));
        CHECK(!s->voice->OutStreamOpen(1));
    }
    ev.sent.clear();
    for (int i = 1; i <= 100; i++)
        Tick(m, ev, 0.05 + i * 0.01);
    CHECK(ev.sent.empty());
    // the next inbound voice opens a new stream
    Media(m, ev, FromHex(TS1_C), DMR_C, 1.1);
    CHECK_EQ(ev.in.size(), size_t(2));
    if (ev.in.size() == 2)
        CHECK(ev.in[1].d.streamId != ev.in[0].d.streamId);
}

TEST(lc_header_immediate_then_voice_is_paced_to_dmr_endpoint)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    Out(m, ev, RPT_A, Dmrd(0x21), 0);
    CHECK_EQ(ev.sent.size(), size_t(1));
    if (ev.sent.size() == 1)
    {
        CHECK(ev.sent[0].s == EHyteraSocket::DMR);
        CHECK_EQ(ev.sent[0].pair, 0u);
        CHECK(ev.sent[0].to == DMR_C);
        CHECK_EQ(ev.sent[0].pkt[8], 0x01);
        CHECK_EQ(SlotType(ev.sent[0].pkt), SLOT_VOICE_LC_HEADER);
    }
    Out(m, ev, RPT_A, Dmrd(0x02), 0);
    CHECK_EQ(ev.sent.size(), size_t(1));
    Tick(m, ev, 0.179);
    CHECK_EQ(ev.sent.size(), size_t(1));
    Tick(m, ev, 0.180);
    CHECK_EQ(ev.sent.size(), size_t(2));
    if (ev.sent.size() == 2)
    {
        CHECK_EQ(ev.sent[1].pkt[8], 0x01);
        CHECK(ev.sent[1].to == DMR_C);
    }
}

TEST(hr1065_outbound_uses_plain_hmtp_on_the_p2p_endpoint)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(RPT_B, true, false), ev);
    const SAddr hmtp{IP_C, 62000};
    Reg(m, hmtp);
    ev.sent.clear();
    Out(m, ev, RPT_B, Dmrd(0x21), 0);
    CHECK_EQ(ev.sent.size(), size_t(1));
    if (ev.sent.size() == 1)
    {
        const Bytes &w = ev.sent[0].pkt;
        CHECK(ev.sent[0].s == EHyteraSocket::P2P);
        CHECK(ev.sent[0].to == hmtp);
        CHECK_EQ(w.size(), size_t(76));
        CHECK(w.size() >= 4 && Bytes(w.begin(), w.begin() + 4) == (Bytes{'H', 'M', 'T', 'P'}));
        if (auto body = UnwrapHmtpMedia(w.data(), w.size()))
            CHECK_EQ(SlotType(*body), SLOT_VOICE_LC_HEADER);
        else
            CHECK(false);
    }
    CHECK(On(ev, EHyteraSocket::DMR).empty());
}

TEST(private_transmit_and_unregistered_transmit_gate)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    Out(m, ev, RPT_A, Dmrd(0x61, 0x10203040, 9001, 1234567), 0);
    CHECK_EQ(ev.sent.size(), size_t(1));
    if (ev.sent.size() == 1)
        CHECK_EQ(ev.sent[0].pkt[MEDIA_CALL_TYPE_OFFSET], CALL_PRIVATE);
    // no session of that ID: dropped, one Debug per reason
    Out(m, ev, RPT_C, Dmrd(0x21), 1);
    Out(m, ev, RPT_C, Dmrd(0x21, 0x10203041), 2);
    CHECK_EQ(ev.sent.size(), size_t(1));
    CHECK_EQ(ev.debug.size(), size_t(1));
    // the session goes: dropped from then on
    CHECK(m.Drop(RPT_A, "dropped"));
    Out(m, ev, RPT_A, Dmrd(0x21, 0x10203042), 3);
    CHECK_EQ(ev.sent.size(), size_t(1));
}

TEST(outbound_needs_an_endpoint)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Reg(m, P2P_C);   // announced, no DMR endpoint yet
    ev.sent.clear();
    Out(m, ev, RPT_A, Dmrd(0x21), 0);
    Out(m, ev, RPT_A, Dmrd(0x21, 0x10203041), 1);
    CHECK(ev.sent.empty());
    CHECK_EQ(ev.debug.size(), size_t(1));
    Feed(m, EHyteraSocket::DMR, 0, KEEPALIVE, DMR_C, 2);
    ev.sent.clear();
    Out(m, ev, RPT_A, Dmrd(0x21, 0x10203042), 2);
    CHECK_EQ(ev.sent.size(), size_t(1));
}

namespace
{
// the DMRDs of the captured SMS, which urfd gives for a repeater
std::vector<SDmrd> SmsOut(uint32_t stream)
{
    CHyteraData d;
    std::vector<SDmrd> out;
    for (const Bytes &b : ReadHexLines("tests/vectors/hytera/sms_private_hello_ts1.hex"))
        if (auto x = d.Translate(b.data(), b.size(), RPT_A, 1.0))
        {
            out.push_back(*x);
            out.back().streamId = stream;
        }
    return out;
}
}

TEST(sms_goes_out_paced_and_gives_the_slot_back)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    const auto sms = SmsOut(0x0A0B0C0D);
    CHECK_EQ(sms.size(), size_t(10));
    if (sms.size() != 10)
        return;
    // the first at once, the others 60 ms apart although they came at once
    for (const SDmrd &d : sms)
        Out(m, ev, RPT_A, d, 10.0);
    CHECK_EQ(ev.sent.size(), size_t(1));
    for (int i = 1; i <= 80; i++)
        Tick(m, ev, 10.0 + 0.01 * i);
    CHECK_EQ(ev.sent.size(), size_t(10));
    for (size_t i = 0; i < ev.sent.size() && i < 10; i++)
    {
        CHECK_EQ(int(ev.sent[i].pkt[MEDIA_SEQUENCE_OFFSET]), int(i));
        CHECK_EQ(int(*DataSlotDtype(SlotType(ev.sent[i].pkt))), int(sms[i].dtypeVseq));
        if (i)
            CHECK(ev.sent[i].t - ev.sent[i - 1].t > 0.045 && ev.sent[i].t - ev.sent[i - 1].t < 0.075);
    }
    // the slot is free again after the gap: the next call has its start buffer
    CHECK(m.NextDeadline() < 13.0);
    Tick(m, ev, 12.5);
    CHECK(m.NextDeadline() > 13.0);
    ev.sent.clear();
    Out(m, ev, RPT_A, Dmrd(0x21, 0x10203050), 13.0);
    CHECK_EQ(ev.sent.size(), size_t(1));
    Out(m, ev, RPT_A, Dmrd(0x10, 0x10203050), 13.0);
    Tick(m, ev, 13.1);
    CHECK_EQ(ev.sent.size(), size_t(1));
    Tick(m, ev, 13.181);
    CHECK_EQ(ev.sent.size(), size_t(2));
}

TEST(call_after_sms_keeps_its_header)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    const auto sms = SmsOut(0x0A0B0C0D);
    if (sms.size() != 10)
    {
        CHECK(false);
        return;
    }
    // right behind the last burst
    Out(m, ev, RPT_A, sms[4], 10.0);
    Out(m, ev, RPT_A, Dmrd(0x21, 0x10203050), 10.3);
    CHECK_EQ(ev.sent.size(), size_t(2));
    if (ev.sent.size() == 2)
        CHECK_EQ(SlotType(ev.sent[1].pkt), SLOT_VOICE_LC_HEADER);
    // before the last burst is out: behind it, and no burst is lost to the voice
    CFake ev2;
    CHyteraMaster m2(MediaCfg(), ev2);
    Setup(m2, ev2);
    for (const SDmrd &d : sms)
        Out(m2, ev2, RPT_A, d, 10.0);
    Out(m2, ev2, RPT_A, Dmrd(0x21, 0x10203050), 10.0);
    Out(m2, ev2, RPT_A, Dmrd(0x10, 0x10203050), 10.0);
    for (int i = 1; i <= 100; i++)
        Tick(m2, ev2, 10.0 + 0.01 * i);
    CHECK_EQ(ev2.sent.size(), size_t(12));
    if (ev2.sent.size() == 12)
    {
        CHECK_EQ(SlotType(ev2.sent[9].pkt), SLOT_DATA_BLOCK);
        CHECK_EQ(SlotType(ev2.sent[10].pkt), SLOT_VOICE_LC_HEADER);
        CHECK_EQ(SlotType(ev2.sent[11].pkt), SLOT_VOICE_A);
    }
}

TEST(sms_that_does_not_go_out_is_reported)
{
    const uint32_t A = 0x0A0B0C0D, B = 0x0A0B0C0E;
    const auto a = SmsOut(A), b = SmsOut(B);
    using Cut = std::vector<std::pair<uint32_t, std::string>>;
    // the repeater ends its session, or begins a new one, while bursts of both wait
    for (const bool again : {false, true})
    {
        CFake ev;
        CHyteraMaster m(MediaCfg(), ev);
        Setup(m, ev);
        for (const auto *sms : {&a, &b})
            for (const SDmrd &d : *sms)
                Out(m, ev, RPT_A, d, 10.0);
        CHECK(m.IsWaiting(A) && m.IsWaiting(B) && !m.IsWaiting(B + 1));
        for (int i = 1; i <= 60; i++)
            Tick(m, ev, 10.0 + 0.01 * i);
        CHECK(!m.IsWaiting(A) && m.IsWaiting(B));
        CHECK(ev.cut.empty());
        if (again)
            Reg(m, {IP_C, 51000}, 10.7);
        else
            m.Drop(RPT_A, "dropped");
        CHECK_EQ(ev.removed.size(), size_t(1));
        CHECK(ev.cut == (Cut{{B, "the repeater is gone"}}));
        CHECK(!m.IsWaiting(B));
    }
    // without a session, and behind too many
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Out(m, ev, RPT_A, a[0], 10.0);
    CHECK(ev.cut == (Cut{{A, "the repeater is not ready"}}));
    ev.cut.clear();
    Setup(m, ev);
    for (size_t i = 0; i <= CHyteraPacer::MAX_DATA; i++)     // the first goes at once
        Out(m, ev, RPT_A, a[1], 10.0);
    CHECK(ev.cut.empty());
    Out(m, ev, RPT_A, b[0], 10.0);
    CHECK(ev.cut == (Cut{{B, "too many messages wait"}}));
}

TEST(new_stream_does_not_dump_active_voice_queue)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    const uint32_t streamA = 0x01010101, streamB = 0x02020202;
    Out(m, ev, RPT_A, Dmrd(0x04, streamA), 0);
    CHECK_EQ(ev.sent.size(), size_t(1));
    if (ev.sent.size() == 1)
        CHECK_EQ(ev.sent[0].pkt[8], 0x02);
    Out(m, ev, RPT_A, Dmrd(0x05, streamA), 0);
    Out(m, ev, RPT_A, Dmrd(0x01, streamA), 0);
    Tick(m, ev, 0.180);
    CHECK_EQ(ev.sent.size(), size_t(2));
    size_t queuedBefore = 0;
    if (const SHyteraSession *s = Sess(m, IP_C))
        queuedBefore = s->pacer->Queued(1);
    Out(m, ev, RPT_A, Dmrd(0x04, streamB), 0.180);
    if (const SHyteraSession *s = Sess(m, IP_C))
        CHECK_EQ(s->pacer->Queued(1), queuedBefore);
    CHECK_EQ(ev.sent.size(), size_t(2));
    Tick(m, ev, 0.240);
    CHECK_EQ(ev.sent.size(), size_t(3));
}

TEST(rdac_rssi_poll_stamps_the_busy_slot)
{
    // the repeater of the capture, ID 123461 (RYSEN test_rdac_rssi_poll_matches_ipsc2_and_stamps_the_busy_slot):
    // polling needs the finished RDAC exchange, so the identity runs it
    const uint32_t captureId = 123461;
    CFake ev;
    CHyteraMaster m(MediaCfg(captureId, false, true), ev);
    Reg(m, P2P_C);
    RunRdac(m, IP_C, 0, 0, captureId);
    Feed(m, EHyteraSocket::DMR, 0, KEEPALIVE, DMR_C, 0);
    Feed(m, EHyteraSocket::RDAC, 0, KEEPALIVE, RDAC_C, 0);
    CHECK_EQ(ev.regs.size(), size_t(1));
    // the repeater's transport ack of seq 6: the capture's ack of 5, renumbered (RYSEN sets the counter to 6)
    Bytes ack = FromHex(RDAC_CAPTURE_REPEATER_ACK);
    ack[6] = 0x00;
    ack[7] = 0x06;
    ack[10] = ack[11] = 0;
    if (auto sum = HrnpChecksum(ack))
    {
        ack[10] = uint8_t(*sum >> 8);
        ack[11] = uint8_t(*sum);
    }
    Feed(m, EHyteraSocket::RDAC, 0, ack, RDAC_C, 1);
    Feed(m, EHyteraSocket::RDAC, 0, FromHex(RDAC_CAPTURE_CALL_START), RDAC_C, 1);
    Feed(m, EHyteraSocket::RDAC, 0, FromHex(RDAC_CAPTURE_RSSI_REPLY), RDAC_C, 1);
    CHECK(!ev.sent.empty() && ev.sent.back().pkt == BuildHrnpAck(6));
    ev.sent.clear();

    Bytes header = Ts2Header();
    Media(m, ev, header, DMR_C, 10);
    auto rdac = On(ev, EHyteraSocket::RDAC);
    CHECK_EQ(rdac.size(), size_t(1));
    if (rdac.size() == 1)
    {
        CHECK_EQ(rdac[0].pkt, FromHex(RDAC_CAPTURE_RSSI_REQUEST));
        CHECK(rdac[0].to == RDAC_C);
    }
    CHECK_EQ(ev.in.size(), size_t(1));
    if (ev.in.size() == 1)
    {
        CHECK_EQ(ev.in[0].d.slot, 2);
        CHECK_EQ(ev.in[0].d.rssi, 71);   // value from the capture RDAC_CAPTURE_RSSI_REPLY: TS2 at -71 dBm
    }
    header[MEDIA_SEQUENCE_OFFSET]++;
    Media(m, ev, header, DMR_C, 10.5);
    CHECK_EQ(On(ev, EHyteraSocket::RDAC).size(), size_t(1));
    CHECK_EQ(ev.in.size(), size_t(2));
}

TEST(outbound_gap_synthesizes_terminator)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    // the header at 0, three voice bursts 60 ms apart, then nothing; Maintenance every 10 ms
    const uint8_t voices[] = {0x10, 0x01, 0x02};
    Clock lastDmrd = 0;
    bool fired = false;
    for (int i = 0; i <= 318; i++)
    {
        const Clock now = i * 0.01;
        if (i == 0)
            Out(m, ev, RPT_A, Dmrd(0x21), now);
        else if (i % 6 == 0 && i / 6 <= 3)
        {
            Out(m, ev, RPT_A, Dmrd(voices[i / 6 - 1]), now);
            lastDmrd = now;
        }
        Tick(m, ev, now);
        const SHyteraSession *s = Sess(m, IP_C);
        if (!fired && s && !s->voice->OutStreamOpen(1))
        {
            fired = true;
            CHECK(now >= lastDmrd + OUTBOUND_GAP_TIMEOUT_S - 1e-6);
            // the slot starts afresh, the terminator goes out at once past the pacer
            CHECK(!s->pacer->IsActive(1));
            CHECK_EQ(s->pacer->Queued(1), size_t(0));
        }
    }
    CHECK(fired);
    std::vector<SSent> terms;
    size_t voiceSent = 0;
    for (const SSent &x : ev.sent)
    {
        if (SlotType(x.pkt) == SLOT_VOICE_LC_TERMINATOR)
            terms.push_back(x);
        else if (SlotType(x.pkt) != SLOT_VOICE_LC_HEADER)
            voiceSent++;
    }
    CHECK_EQ(voiceSent, size_t(3));
    CHECK_EQ(terms.size(), size_t(1));
    if (terms.size() == 1)
    {
        CHECK(terms[0].t >= lastDmrd + OUTBOUND_GAP_TIMEOUT_S - 1e-6);
        CHECK(terms[0].t < lastDmrd + 1.61);
        CHECK(ev.sent.back().pkt == terms[0].pkt);
        CHECK(terms[0].to == DMR_C);
    }

    // the next call: its header at once, its first voice after the 180 ms start buffer
    const size_t before = ev.sent.size();
    Out(m, ev, RPT_A, Dmrd(0x21, 0x50505050), 5.0);
    Out(m, ev, RPT_A, Dmrd(0x10, 0x50505050), 5.0);
    CHECK_EQ(ev.sent.size(), before + 1);
    Tick(m, ev, 5.179);
    CHECK_EQ(ev.sent.size(), before + 1);
    Tick(m, ev, 5.180);
    CHECK_EQ(ev.sent.size(), before + 2);
}

TEST(header_right_after_gap_terminator_keeps_start_buffer)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    Out(m, ev, RPT_A, Dmrd(0x21), 0);
    Out(m, ev, RPT_A, Dmrd(0x10), 0.06);
    Tick(m, ev, 0.24);   // the burst goes out, the slot is active
    Tick(m, ev, 0.06 + OUTBOUND_GAP_TIMEOUT_S);
    CHECK(!ev.sent.empty() && SlotType(ev.sent.back().pkt) == SLOT_VOICE_LC_TERMINATOR);
    // a new call right after the terminator: its header is not lost, its voice waits the 180 ms
    const Clock t = 0.06 + OUTBOUND_GAP_TIMEOUT_S + 0.01;
    const size_t before = ev.sent.size();
    Out(m, ev, RPT_A, Dmrd(0x21, 0x60606060), t);
    Out(m, ev, RPT_A, Dmrd(0x10, 0x60606060), t);
    CHECK_EQ(ev.sent.size(), before + 1);
    if (ev.sent.size() == before + 1)
        CHECK_EQ(SlotType(ev.sent.back().pkt), SLOT_VOICE_LC_HEADER);
    Tick(m, ev, t + 0.179);
    CHECK_EQ(ev.sent.size(), before + 1);
    Tick(m, ev, t + 0.180);
    CHECK_EQ(ev.sent.size(), before + 2);
}

TEST(outbound_drop_reason_forgotten_with_the_session)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Reg(m, P2P_C);   // announced, no DMR endpoint
    Out(m, ev, RPT_A, Dmrd(0x21), 0);
    CHECK_EQ(ev.debug.size(), size_t(1));
    CHECK(m.Drop(RPT_A, "dropped"));
    Reg(m, P2P_C, 1);   // the same repeater again, still no endpoint: logged again
    Out(m, ev, RPT_A, Dmrd(0x21, 0x10203041), 1);
    CHECK_EQ(Containing(ev.debug, "suppressed: DMR service endpoint"), size_t(2));
}

TEST(next_deadline_covers_outbound_gap)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev, 0);
    Out(m, ev, RPT_A, Dmrd(0x21), 30);
    Out(m, ev, RPT_A, Dmrd(0x10), 30.3);
    Tick(m, ev, 30.48);   // the burst goes out, the pacer is idle
    CHECK(m.NextDeadline() == 30.3 + OUTBOUND_GAP_TIMEOUT_S);
    Tick(m, ev, m.NextDeadline());
    if (const SHyteraSession *s = Sess(m, IP_C))
        CHECK(!s->voice->OutStreamOpen(1));
}

TEST(inbound_call_end_is_left_to_the_stream_timeout)
{
    // as the IPSC master: a repeater call without its terminator ends by urfd's stream timeout in the host; the
    // master sends nothing more and keeps no inbound timer. The next over of the repeater opens a new stream.
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev, 0);
    Media(m, ev, FromHex(TS1_HEADER), DMR_C, 0);
    Media(m, ev, FromHex(TS1_C), DMR_C, 0.06);
    Media(m, ev, FromHex(TS1_D), DMR_C, 0.12);
    CHECK_EQ(ev.in.size(), size_t(3));
    CHECK(m.NextDeadline() == 0.12 + 60);   // the keepalive watchdog only
    for (int i = 1; i <= 50; i++)
        Tick(m, ev, 0.12 + i * 0.1);
    CHECK_EQ(ev.in.size(), size_t(3));
    Media(m, ev, WithSeq(TS1_HEADER, 0x21), DMR_C, 6);
    CHECK_EQ(ev.in.size(), size_t(4));
    if (ev.in.size() == 4)
        CHECK(ev.in[3].d.streamId != ev.in[0].d.streamId);
}

TEST(dmr_endpoint_follows_source_port)
{
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    const SAddr moved{IP_C, 50999};
    Feed(m, EHyteraSocket::DMR, 0, KEEPALIVE, moved, 1);
    ev.sent.clear();
    Out(m, ev, RPT_A, Dmrd(0x21), 1);
    CHECK_EQ(ev.sent.size(), size_t(1));
    if (ev.sent.size() == 1)
        CHECK(ev.sent[0].to == moved);
    // media from yet another port moves it as well
    const SAddr again{IP_C, 50998};
    Media(m, ev, FromHex(TS1_HEADER), again, 2);
    ev.sent.clear();
    Out(m, ev, RPT_A, Dmrd(0x21, 0x10203041), 2);
    CHECK_EQ(ev.sent.size(), size_t(1));
    if (ev.sent.size() == 1)
        CHECK(ev.sent[0].to == again);
}

TEST(senddmrd_reaches_only_that_repeater)
{
    CFake ev;
    SHyteraMasterConfig c = MediaCfg();
    c.identities[IP_A] = SHyteraIdentity{RPT_B, false, false, {}};
    CHyteraMaster m(c, ev);
    Setup(m, ev);   // IP_C, pair 0
    const SAddr dmrA{IP_A, 50003};
    Reg(m, {IP_A, 50000});
    Feed(m, EHyteraSocket::DMR, 1, KEEPALIVE, dmrA, 0);
    ev.sent.clear();
    Out(m, ev, RPT_A, Dmrd(0x21), 0);
    Out(m, ev, RPT_A, Dmrd(0x10), 0);
    Out(m, ev, RPT_B, Dmrd(0x21, 0x70707070), 0);
    for (int i = 1; i <= 30; i++)
        Tick(m, ev, i * 0.01);
    CHECK_EQ(ev.sent.size(), size_t(3));
    for (const SSent &x : ev.sent)
    {
        CHECK(x.s == EHyteraSocket::DMR);
        const bool toC = x.to == DMR_C && x.pair == 0;
        const bool toA = x.to == dmrA && x.pair == 1;
        CHECK(toC || toA);
        // the stream of RPT_B carries 0x70707070's call only
        if (toA)
            CHECK_EQ(SlotType(x.pkt), SLOT_VOICE_LC_HEADER);
    }
    CHECK_EQ(size_t(std::count_if(ev.sent.begin(), ev.sent.end(), [&](const SSent &x) { return x.to == DMR_C; })),
             size_t(2));
}

// ---- colour code ----

namespace
{
// a captured media packet on another colour code: its slot type (header, terminator) or EMB (B..F) encoded again
Bytes Recoloured(const char *hex, uint8_t cc, uint8_t seq)
{
    Bytes p = WithSeq(hex, seq);
    auto burst = *HyteraPayloadToDmrd(p.data() + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN);
    const uint16_t slot = SlotType(p);
    if (slot == SLOT_VOICE_LC_HEADER || slot == SLOT_VOICE_LC_TERMINATOR)
        SetBurstSlotType(burst.data(), cc, slot == SLOT_VOICE_LC_HEADER ? 1 : 2);
    else
        RecolourVoiceBurst(burst.data(), cc, 0);   // the capture's EMBs are clean: no fallback
    const auto wire = *DmrdPayloadToHytera(burst.data(), burst.size(), p[MEDIA_PAYLOAD_OFFSET + 32]);
    std::copy(wire.begin(), wire.end(), p.begin() + MEDIA_PAYLOAD_OFFSET);
    p[MEDIA_COLOR_CODE_OFFSET] = p[MEDIA_COLOR_CODE_OFFSET + 1] = uint8_t(cc << 4 | cc);
    return p;
}

// the colour code of the last header sent to the repeater, 99 for none
uint8_t SentHeaderColourCode(const CFake &ev)
{
    for (auto it = ev.sent.rbegin(); it != ev.sent.rend(); ++it)
        if (SlotType(it->pkt) == SLOT_VOICE_LC_HEADER)
        {
            const auto b = *HyteraPayloadToDmrd(it->pkt.data() + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN);
            return SlotTypeColourCode(b.data(), 1).value_or(98);
        }
    return 99;
}

SDmrd ValidHeader(uint32_t stream)
{
    SDmrd d = Dmrd(0x21, stream);
    d.payload = BptcBuildBurst({0x00, 0x00, 0x00, 0x00, 0x23, 0x29, 0x12, 0xD6, 0x87}, 1);
    return d;
}
}   // namespace

TEST(colour_code_default_until_learned)
{
    CFake ev;
    SHyteraMasterConfig c = MediaCfg();
    c.colourCode = 2;
    CHyteraMaster m(c, ev);
    Setup(m, ev);
    const SHyteraSession *s = Sess(m, IP_C);
    CHECK(s && s->announced);
    if (!s)
        return;
    CHECK_EQ(s->colourCode, 2);
    CHECK(s->colourSource == EHyteraColourSource::DEFAULT);
    CHECK_EQ(std::string(ColourSourceText(s->colourSource)), std::string("default"));
    Out(m, ev, RPT_A, ValidHeader(0x01), 0);
    CHECK_EQ(SentHeaderColourCode(ev), 2);
    CHECK_EQ(ev.sent.back().pkt[MEDIA_COLOR_CODE_OFFSET], 0x22);

    // the RD985 capture is on colour code 1: learned from its header, logged once
    Media(m, ev, FromHex(TS1_HEADER));
    CHECK_EQ(s->colourCode, 1);
    CHECK(s->colourSource == EHyteraColourSource::LEARNED);
    CHECK_EQ(std::string(ColourSourceText(s->colourSource)), std::string("learned"));
    CHECK_EQ(ev.info.size(), size_t(1));
    CHECK_EQ(Containing(ev.info, "colour code 1"), size_t(1));
    Media(m, ev, FromHex(TS1_D));
    Media(m, ev, FromHex(TS1_TERM));
    CHECK_EQ(ev.info.size(), size_t(1));
    Out(m, ev, RPT_A, ValidHeader(0x02), 1);
    CHECK_EQ(SentHeaderColourCode(ev), 1);

    // a change needs the new value in two consecutive clean fields, here the EMBs of two voice bursts; logged once
    Media(m, ev, Recoloured(TS1_D, 6, 0x40));
    CHECK_EQ(s->colourCode, 1);
    Media(m, ev, Recoloured(TS1_E, 6, 0x41));
    CHECK_EQ(s->colourCode, 6);
    Media(m, ev, Recoloured(TS1_F, 6, 0x42));
    CHECK_EQ(ev.info.size(), size_t(2));
    CHECK_EQ(Containing(ev.info, "colour code 6"), size_t(1));
    Out(m, ev, RPT_A, ValidHeader(0x03), 3);
    CHECK_EQ(SentHeaderColourCode(ev), 6);

    // a single stray field does not switch: the learned value in between starts the count again
    Media(m, ev, Recoloured(TS1_HEADER, 9, 0x50));
    Media(m, ev, Recoloured(TS1_D, 6, 0x51));
    Media(m, ev, Recoloured(TS1_E, 9, 0x52));
    CHECK_EQ(s->colourCode, 6);
    Media(m, ev, Recoloured(TS1_F, 6, 0x57));
    // header and terminator in a row; a damaged field teaches nothing and does not count
    Media(m, ev, Recoloured(TS1_HEADER, 9, 0x53));
    Bytes bad = Recoloured(TS1_TERM, 4, 0x54);
    bad[MEDIA_PAYLOAD_OFFSET + (12 ^ 1)] ^= 0x01;
    Media(m, ev, bad);
    CHECK_EQ(s->colourCode, 6);
    Media(m, ev, Recoloured(TS1_TERM, 9, 0x55));
    CHECK_EQ(s->colourCode, 9);
    CHECK_EQ(Containing(ev.info, "colour code 9"), size_t(1));
    // burst A has no colour code: nothing changes
    Media(m, ev, WithSeq(TS1_C, 0x56));
    CHECK_EQ(s->colourCode, 9);
}

TEST(colour_code_zeroed_burst_teaches_nothing)
{
    // an all-zero EMB is the codeword of colour code 0, PI 0, LCSS 0; a zeroed burst (lost-frame fill) is no evidence
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    const SHyteraSession *s = Sess(m, IP_C);
    CHECK(s != nullptr);
    if (!s)
        return;
    Bytes zero = WithSeq(TS1_D, 0x30);   // 8888, burst B
    std::fill(zero.begin() + MEDIA_PAYLOAD_OFFSET, zero.begin() + MEDIA_PAYLOAD_OFFSET + MEDIA_PAYLOAD_LEN, 0);
    Media(m, ev, zero);
    CHECK(!s->learnedColourCode.has_value());
    CHECK(s->colourSource == EHyteraColourSource::DEFAULT);
    // also not after a learned value: two zeroed bursts in a row switch nothing
    Media(m, ev, Recoloured(TS1_HEADER, 5, 0x31));
    CHECK_EQ(s->colourCode, 5);
    zero[MEDIA_SEQUENCE_OFFSET] = 0x32;
    Media(m, ev, zero);
    zero[MEDIA_SEQUENCE_OFFSET] = 0x33;
    Media(m, ev, zero);
    CHECK_EQ(s->colourCode, 5);
    CHECK_EQ(Containing(ev.info, "colour code 0"), size_t(0));
}

TEST(colour_code_learned_equal_to_the_one_in_use_is_not_logged)
{
    // a repeater on colour code 1 with the default 1: nothing to tell
    CFake ev;
    CHyteraMaster m(MediaCfg(), ev);
    Setup(m, ev);
    Media(m, ev, FromHex(TS1_HEADER));
    const SHyteraSession *s = Sess(m, IP_C);
    CHECK(s && s->colourSource == EHyteraColourSource::LEARNED);
    CHECK(ev.info.empty());
}

TEST(colour_code_configured_wins_mismatch_logged_once)
{
    CFake ev;
    SHyteraMasterConfig c = MediaCfg();
    c.colourCode = 2;
    c.identities[IP_C].colourCode = 3;
    CHyteraMaster m(c, ev);
    Setup(m, ev);
    const SHyteraSession *s = Sess(m, IP_C);
    CHECK(s != nullptr);
    if (!s)
        return;
    CHECK_EQ(s->colourCode, 3);
    CHECK(s->colourSource == EHyteraColourSource::CONFIGURED);
    CHECK_EQ(std::string(ColourSourceText(s->colourSource)), std::string("configured"));
    Media(m, ev, FromHex(TS1_HEADER));   // colour code 1
    Media(m, ev, FromHex(TS1_D));
    Media(m, ev, FromHex(TS1_TERM));
    CHECK_EQ(s->colourCode, 3);
    CHECK(s->colourSource == EHyteraColourSource::CONFIGURED);
    CHECK_EQ(ev.info.size(), size_t(1));
    CHECK_EQ(Containing(ev.info, "colour code 1"), size_t(1));
    CHECK_EQ(Containing(ev.info, "configured 3"), size_t(1));
    Out(m, ev, RPT_A, ValidHeader(0x01), 0);
    CHECK_EQ(SentHeaderColourCode(ev), 3);
    // the same colour code as configured: no line
    Media(m, ev, Recoloured(TS1_HEADER, 3, 0x60));
    CHECK_EQ(ev.info.size(), size_t(1));
}

TEST(colour_code_follows_reconfigure_and_resets_with_the_session)
{
    CFake ev;
    SHyteraMasterConfig c = MediaCfg();
    CHyteraMaster m(c, ev);
    Setup(m, ev);
    const SHyteraSession *s = Sess(m, IP_C);
    CHECK(s != nullptr);
    if (!s)
        return;
    CHECK_EQ(s->colourCode, 1);
    CHECK(s->colourSource == EHyteraColourSource::DEFAULT);

    // another default; then an override for this repeater: the session stays
    c.colourCode = 7;
    m.Reconfigure(c);
    s = Sess(m, IP_C);
    CHECK(s != nullptr);
    if (!s)
        return;
    CHECK_EQ(s->colourCode, 7);
    c.identities[IP_C].colourCode = 12;
    m.Reconfigure(c);
    s = Sess(m, IP_C);
    CHECK(s != nullptr);
    if (!s)
        return;
    CHECK(ev.removed.empty());
    CHECK_EQ(s->colourCode, 12);
    CHECK(s->colourSource == EHyteraColourSource::CONFIGURED);

    // the override gone: the learned value
    Media(m, ev, Recoloured(TS1_HEADER, 5, 0x10));
    c.identities[IP_C].colourCode.reset();
    m.Reconfigure(c);
    CHECK_EQ(s->colourCode, 5);
    CHECK(s->colourSource == EHyteraColourSource::LEARNED);

    // a new registration of the repeater is a new session: back to the default until it transmits
    Reg(m, P2P_C, 2);
    s = Sess(m, IP_C);
    CHECK(s != nullptr);
    if (!s)
        return;
    CHECK_EQ(s->colourCode, 7);
    CHECK(s->colourSource == EHyteraColourSource::DEFAULT);
}
