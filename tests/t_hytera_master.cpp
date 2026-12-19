// Hytera master state machine tests: sessions, port pairs, registration, redirect, RDAC identity, watchdog.
//
// Ports of RYSEN tests/test_hytera_phase1.py and tests/test_hytera_proxy.py (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>, for many repeaters on one master.
#include "tests/check.h"

#include <cmath>
#include <string>
#include <vector>

#include "core/Dmrd.h"
#include "hytera/HyteraConst.h"
#include "hytera/HyteraMaster.h"
#include "hytera/HyteraRdac.h"
#include "hytera/HyteraWire.h"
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

struct SSent { EHyteraSocket s; unsigned pair; SAddr to; Bytes pkt; };
struct SReg { uint32_t id; bool isNew; std::string callsign; SAddr client; };
struct SRemoved { uint32_t id; std::string why; };

struct CFake : CHyteraMasterEvents
{
    std::vector<SSent> sent;
    std::vector<SReg> regs;
    std::vector<SRemoved> removed;
    std::vector<std::string> debug;
    void Send(EHyteraSocket s, unsigned pair, const SAddr &to, const Bytes &p) override { sent.push_back({s, pair, to, p}); }
    void Registered(const SHyteraSession &s, bool isNew) override
    {
        regs.push_back({s.peerId, isNew, s.rdacState ? s.rdacState->Meta().callsign : std::string(), s.clientAddr});
    }
    void Removed(uint32_t id, const char *why) override { removed.push_back({id, why}); }
    void DmrdIn(const SHyteraSession &, const SDmrd &) override {}
    void Debug(const std::string &s) override { debug.push_back(s); }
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
    c.identities[IP_C] = SHyteraIdentity{RPT_B, false, true};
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
    c.identities[IP_C] = SHyteraIdentity{RPT_B, true, true};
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
    c.identities[IP_C] = SHyteraIdentity{RPT_B, true, true};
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
    c.identities[IP_C] = SHyteraIdentity{RPT_B, false, true};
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
    c.identities[IP_C] = SHyteraIdentity{RPT_B, false, true};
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
    c.identities[IP_A] = SHyteraIdentity{RPT_A, false, true};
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
