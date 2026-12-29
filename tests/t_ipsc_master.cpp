// IPSC master state machine tests. The cases follow RYSEN ipsc_master.py behaviour (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>, with the star topology of this plugin.
#include "tests/check.h"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <string>

#include "core/DataBurst.h"
#include "ipsc/IpscConst.h"
#include "ipsc/IpscMaster.h"

using namespace RPT_NS;

namespace
{
const uint32_t MASTER = 123000;
const uint32_t RPT_A = 123456, RPT_B = 123457, RPT_C = 123458;
const uint32_t IP_A = 0x0A000001, IP_B = 0x0A000002;

struct SSent { SAddr to; Bytes pkt; };
struct SRemoved { uint32_t id; std::string why; };
struct SReg { uint32_t id; bool isNew; uint16_t port; };

struct CFake : CIpscMasterEvents
{
    std::vector<SSent> sent;
    std::vector<SReg> regs;
    std::vector<SRemoved> removed;
    std::vector<SDmrd> dmrds;
    std::vector<std::string> info;
    void Info(const std::string &t) override { info.push_back(t); }
    void Send(const SAddr &to, const Bytes &p) override { sent.push_back({to, p}); }
    void Registered(const SIpscSession &s, bool isNew) override { regs.push_back({s.peerId, isNew, s.addr.port}); }
    void Removed(uint32_t id, const char *why) override { removed.push_back({id, why}); }
    std::vector<std::pair<uint32_t, std::string>> cut;
    void MessageCut(uint32_t stream, const char *why) override { cut.push_back({stream, why}); }
    bool takesData = false;   // [Private] of urfd
    bool DmrdIn(const SIpscSession &, const SDmrd &d) override
    {
        if (!takesData && IsDataDmrd(d))
            return false;
        dmrds.push_back(d);
        return true;
    }
};

SIpscMasterConfig Cfg()
{
    SIpscMasterConfig c;
    c.masterId = MASTER;
    return c;
}

void Put32(Bytes &b, uint32_t v) { for (int s = 24; s >= 0; s -= 8) b.push_back(uint8_t(v >> s)); }

Bytes Req(uint8_t op, uint32_t id, bool status = true)
{
    Bytes b{op};
    Put32(b, id);
    if (status)
    {
        b.push_back(0x6A);
        for (uint8_t x : {0x00, 0x00, 0x00, 0x05, 0x04, 0x02, 0x04, 0x01})
            b.push_back(x);
    }
    return b;
}

void Feed(CIpscMaster &m, const Bytes &p, SAddr from, Clock now) { m.Datagram(p.data(), p.size(), from, now); }

Bytes Hex(const char *h)
{
    Bytes b;
    for (size_t i = 0; h[i] && h[i + 1]; i += 2)
        b.push_back(uint8_t(std::stoi(std::string(h + i, 2), nullptr, 16)));
    return b;
}

void Register(CIpscMaster &m, uint32_t id, SAddr a, Clock now = 0) { Feed(m, Req(MASTER_REG_REQ, id), a, now); }

struct SLine { int ts; int burst; Bytes raw; };
std::vector<SLine> ReadLines(const std::string &name)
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
        l.raw = Hex(hex.c_str());
        out.push_back(l);
    }
    return out;
}

// a group voice packet of the capture, as if repeater `id` had sent it
Bytes AsFrom(const SLine &l, uint32_t id)
{
    Bytes b = l.raw;
    for (int i = 0; i < 4; i++)
        b[1 + i] = uint8_t(id >> (24 - 8 * i));
    return b;
}
}   // namespace

TEST(register_reply_and_peer_list)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    const SAddr a{IP_A, 50000};
    Register(m, RPT_A, a);
    CHECK_EQ(ev.sent.size(), size_t(2));
    if (ev.sent.size() != 2)
        return;
    CHECK(ev.sent[0].to == a);
    CHECK_EQ(ev.sent[0].pkt, Hex("91""0001e078""6a00000005""0001""04020401"));
    CHECK(ev.sent[1].to == a);
    CHECK_EQ(ev.sent[1].pkt[0], uint8_t(PEER_LIST_REPLY));
    CHECK_EQ(ev.sent[1].pkt, Hex("93""0001e078""000b""0001e240""0a000001""c350""6a"));
    CHECK_EQ(ev.regs.size(), size_t(1));
    CHECK(ev.regs[0].isNew);
    CHECK_EQ(m.Sessions().size(), size_t(1));
    CHECK_EQ(m.Sessions()[0]->mode, uint8_t(0x6A));
}

TEST(star_peer_list_hides_others)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    Register(m, RPT_A, {IP_A, 50000});
    ev.sent.clear();
    Register(m, RPT_B, {IP_B, 50001});
    CHECK_EQ(ev.sent.size(), size_t(2));
    // the second repeater's list holds its own entry only, not repeater A
    CHECK_EQ(ev.sent[1].pkt, Hex("93""0001e078""000b""0001e241""0a000002""c351""6a"));
    CHECK_EQ(ev.sent[0].pkt, Hex("91""0001e078""6a00000005""0001""04020401"));   // still one peer
    ev.sent.clear();
    Feed(m, Req(PEER_LIST_REQ, RPT_A, false), {IP_A, 50000}, 1);
    CHECK_EQ(ev.sent.size(), size_t(1));
    CHECK_EQ(ev.sent[0].pkt, Hex("93""0001e078""000b""0001e240""0a000001""c350""6a"));
    ev.sent.clear();
    Feed(m, Req(PEER_LIST_REQ, 999, false), {0x0A0000FF, 1}, 1);   // unknown ID: no answer
    Feed(m, Req(PEER_LIST_REQ, RPT_A, false), {IP_B, 50000}, 1);    // another IP asking for A's entry: no answer
    CHECK_EQ(ev.sent.size(), size_t(0));
}

TEST(alive_reply)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    Register(m, RPT_A, {IP_A, 50000});
    ev.sent.clear();
    Feed(m, Req(MASTER_ALIVE_REQ, RPT_A), {IP_A, 50000}, 5);
    CHECK_EQ(ev.sent.size(), size_t(1));
    CHECK_EQ(ev.sent[0].pkt, Hex("97""0001e078""6a00000005""04020401"));
    ev.sent.clear();
    Feed(m, Req(MASTER_ALIVE_REQ, RPT_B), {IP_A, 50000}, 5);   // not registered
    CHECK_EQ(ev.sent.size(), size_t(0));
}

TEST(dereg)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    Register(m, RPT_A, {IP_A, 50000});
    ev.sent.clear();
    Feed(m, Req(DE_REG_REQ, RPT_A, false), {IP_A, 50000}, 1);
    CHECK_EQ(ev.sent.size(), size_t(1));
    CHECK_EQ(ev.sent[0].pkt, Hex("9b""0001e078"));
    CHECK_EQ(ev.removed.size(), size_t(1));
    CHECK_EQ(ev.removed[0].id, RPT_A);
    CHECK_EQ(ev.removed[0].why, std::string("deregistered"));
    CHECK_EQ(m.Sessions().size(), size_t(0));
}

TEST(keepalive_timeout)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    Register(m, RPT_A, {IP_A, 50000}, 100);
    Register(m, RPT_B, {IP_B, 50001}, 100);
    CHECK_EQ(m.NextDeadline(), 160.0);
    Feed(m, Req(MASTER_ALIVE_REQ, RPT_A), {IP_A, 50000}, 159);
    m.Maintenance(160.05);   // B: 60.05 s without a packet; A: alive at 159
    CHECK_EQ(ev.removed.size(), size_t(1));
    CHECK_EQ(ev.removed[0].id, RPT_B);
    CHECK_EQ(ev.removed[0].why, std::string("timeout"));
    CHECK_EQ(m.Sessions().size(), size_t(1));
    m.Maintenance(219.0);    // exactly 60 s after A's alive: still there
    CHECK_EQ(m.Sessions().size(), size_t(1));
    m.Maintenance(219.1);
    CHECK_EQ(m.Sessions().size(), size_t(0));
    CHECK_EQ(ev.removed.size(), size_t(2));
}

TEST(any_packet_of_a_peer_keeps_it_alive)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    Register(m, RPT_A, {IP_A, 50000}, 0);
    Bytes junk = Req(0x55, RPT_A, false);
    Feed(m, junk, {IP_A, 50000}, 50);
    Feed(m, junk, {IP_B, 50000}, 55);   // another IP does not count
    m.Maintenance(100);
    CHECK_EQ(m.Sessions().size(), size_t(1));
    m.Maintenance(110.1);
    CHECK_EQ(m.Sessions().size(), size_t(0));
}

TEST(reregister_same_ip_new_port_keeps_session)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    Register(m, RPT_A, {IP_A, 50000}, 0);
    CIpscVoice *voice = m.Sessions()[0]->voice.get();
    ev.sent.clear();
    Register(m, RPT_A, {IP_A, 50077}, 10);
    CHECK_EQ(ev.regs.size(), size_t(2));
    CHECK(!ev.regs[1].isNew);
    CHECK_EQ(int(ev.regs[1].port), 50077);
    CHECK_EQ(m.Sessions().size(), size_t(1));
    CHECK_EQ(int(m.Sessions()[0]->addr.port), 50077);
    CHECK(m.Sessions()[0]->voice.get() == voice);
    CHECK_EQ(m.Sessions()[0]->since, 0.0);
    CHECK_EQ(m.Sessions()[0]->lastKa, 10.0);
    CHECK_EQ(ev.sent.size(), size_t(2));
    CHECK_EQ(int(ev.sent[0].to.port), 50077);
    CHECK_EQ(ev.sent[1].pkt, Hex("93""0001e078""000b""0001e240""0a000001""c39d""6a"));   // the new port, 50077
    CHECK_EQ(ev.removed.size(), size_t(0));
}

TEST(reregister_other_ip_refused)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    Register(m, RPT_A, {IP_A, 50000});
    ev.sent.clear();
    Register(m, RPT_A, {IP_B, 50000}, 5);
    CHECK_EQ(ev.sent.size(), size_t(0));
    CHECK_EQ(ev.regs.size(), size_t(1));
    CHECK_EQ(m.Sessions()[0]->addr.ip, IP_A);
    CHECK_EQ(m.Sessions()[0]->lastKa, 0.0);
}

TEST(unauthenticated_register_ignored)
{
    std::array<uint8_t, 20> key;
    CHECK(CIpscAuth::ParseKey("0123456789abcdef0123456789abcdef01234567", key));
    SIpscMasterConfig c = Cfg();
    c.authKey = key;
    CFake ev;
    CIpscMaster m(c, ev);
    const SAddr a{IP_A, 50000};
    Feed(m, Req(MASTER_REG_REQ, RPT_A), a, 0);   // unsigned
    std::array<uint8_t, 20> other = key;
    other[0] ^= 1;
    Feed(m, CIpscAuth(&other).Sign(Req(MASTER_REG_REQ, RPT_A)), a, 0);   // wrong key
    CHECK_EQ(ev.sent.size(), size_t(0));
    CHECK_EQ(m.Sessions().size(), size_t(0));
    Feed(m, CIpscAuth(&key).Sign(Req(MASTER_REG_REQ, RPT_A)), a, 0);
    CHECK_EQ(m.Sessions().size(), size_t(1));
    CHECK_EQ(ev.sent.size(), size_t(2));
    // the replies carry the digest
    const CIpscAuth good(&key);
    for (const auto &s : ev.sent)
        CHECK(good.Check(s.pkt.data(), s.pkt.size()));
    CHECK_EQ(ev.sent[0].pkt.size(), size_t(1 + 4 + 5 + 2 + 4 + 10));
}

TEST(allowed_ids_and_ips)
{
    SIpscMasterConfig c = Cfg();
    c.allowedIds = {RPT_A, RPT_B};
    c.allowedIps = {IP_A};
    CFake ev;
    CIpscMaster m(c, ev);
    Register(m, RPT_C, {IP_A, 1});   // ID not allowed
    Register(m, RPT_B, {IP_B, 1});   // IP not allowed
    CHECK_EQ(ev.sent.size(), size_t(0));
    CHECK_EQ(m.Sessions().size(), size_t(0));
    Register(m, RPT_A, {IP_A, 1});
    CHECK_EQ(m.Sessions().size(), size_t(1));

    // SIGHUP: A is no longer allowed
    c.allowedIds = {RPT_B};
    c.allowedIps.clear();
    m.Reconfigure(c);
    CHECK_EQ(m.Sessions().size(), size_t(0));
    CHECK_EQ(ev.removed.size(), size_t(1));
    CHECK_EQ(ev.removed[0].id, RPT_A);
}

TEST(max_repeaters)
{
    SIpscMasterConfig c = Cfg();
    c.maxRepeaters = 2;
    CFake ev;
    CIpscMaster m(c, ev);
    Register(m, RPT_A, {IP_A, 1});
    Register(m, RPT_B, {IP_B, 1});
    ev.sent.clear();
    Register(m, RPT_C, {0x0A000003, 1});
    CHECK_EQ(ev.sent.size(), size_t(0));
    CHECK_EQ(m.Sessions().size(), size_t(2));
    Register(m, RPT_A, {IP_A, 2});   // a re-registration is no new session
    CHECK_EQ(ev.sent.size(), size_t(2));
}

TEST(voice_from_unknown_or_wrong_ip_dropped)
{
    const auto lines = ReadLines("lateentry_ipsc_in.txt");
    CHECK(lines.size() > 10);
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    // not registered
    for (const auto &l : lines)
        Feed(m, AsFrom(l, RPT_A), {IP_A, 1}, 0);
    CHECK_EQ(ev.dmrds.size(), size_t(0));
    Register(m, RPT_A, {IP_A, 1});
    // registered, but from another IP
    for (const auto &l : lines)
        Feed(m, AsFrom(l, RPT_A), {IP_B, 1}, 0);
    CHECK_EQ(ev.dmrds.size(), size_t(0));
    // the same packets from the right IP (any port) are accepted
    for (const auto &l : lines)
        Feed(m, AsFrom(l, RPT_A), {IP_A, 4242}, 0);
    CHECK(ev.dmrds.size() > 0);
}

TEST(data_and_xcmp_dropped)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    Register(m, RPT_A, {IP_A, 1});
    const auto lines = ReadLines("lateentry_ipsc_in.txt");
    CHECK(lines.size() > 0);
    for (uint8_t op : {uint8_t(0x83), uint8_t(0x84), uint8_t(XCMP_XNL)})
        for (const auto &l : lines)
        {
            Bytes b = AsFrom(l, RPT_A);
            b[0] = op;
            Feed(m, b, {IP_A, 1}, 1);
        }
    CHECK_EQ(ev.dmrds.size(), size_t(0));
    CHECK_EQ(m.Sessions().size(), size_t(1));
}

namespace
{
// a confirmed message of an XPR 8400 (tests/t_ipsc_data.cpp, IDs replaced), as if RPT_A had sent it
std::vector<Bytes> Message()
{
    std::vector<Bytes> out;
    for (const char *h : {"840001e2408012d68712d6870100006ca62080dd6c5461006e330000000006c0000a800a006043a212d68712d687810039d7007646fc",
                          "840001e2408012d68712d6870100006ca660805e6c55610070130000000008c0000d800a0090444d52474f20544553540000a3ecda7c002e007846cf",
                          "840001e2408012d68712d6870100006ca660805e6c56610071f30000000013800000"})
        out.push_back(AsFrom({2, 0, Hex(h)}, RPT_A));
    return out;
}
}

TEST(private_data_to_dmrd_and_back)
{
    struct CDbg : CFake { std::vector<std::string> msgs; void Debug(const std::string &s) override { msgs.push_back(s); } };
    CDbg ev;
    ev.takesData = true;
    CIpscMaster m(Cfg(), ev);
    m.SetCarriesData(true);
    Register(m, RPT_A, {IP_A, 1});
    Register(m, RPT_B, {IP_B, 1});
    for (const Bytes &b : Message())
        Feed(m, b, {IP_A, 1}, 1);
    CHECK_EQ(ev.dmrds.size(), size_t(2));
    CHECK(ev.msgs.empty());   // the packet that ends a call is none that is dropped
    // from another IP
    for (const Bytes &b : Message())
        Feed(m, b, {IP_B, 1}, 1);
    CHECK_EQ(ev.dmrds.size(), size_t(2));
    CHECK_EQ(ev.msgs.size(), size_t(3));
    ev.sent.clear();
    for (const SDmrd &d : ev.dmrds)
        m.SendDmrd(RPT_B, d, 10.0);
    CHECK_EQ(ev.sent.size(), size_t(1));
    CHECK(m.NextDeadline() < 10.1);
    m.Maintenance(10.1);
    CHECK_EQ(ev.sent.size(), size_t(2));
    for (const SSent &s : ev.sent)
        CHECK(s.to.ip == IP_B && s.pkt.size() >= 50 && s.pkt[0] == PRIVATE_DATA);
    // the same to a group
    ev.dmrds.clear();
    ev.sent.clear();
    for (Bytes b : Message())
    {
        b[0] = GROUP_DATA;
        Feed(m, b, {IP_A, 1}, 1);
    }
    CHECK(ev.dmrds.size() == 2 && !ev.dmrds[0].unit && !ev.dmrds[1].unit);
    for (const SDmrd &d : ev.dmrds)
        m.SendDmrd(RPT_B, d, 20.0);
    m.Maintenance(20.1);
    CHECK(ev.sent.size() == 2 && ev.sent[0].pkt[0] == GROUP_DATA && ev.sent[1].pkt[0] == GROUP_DATA);
}

TEST(private_data_that_does_not_go_out_is_reported)
{
    using Cut = std::vector<std::pair<uint32_t, std::string>>;
    CFake in;
    in.takesData = true;
    CIpscMaster other(Cfg(), in);
    Register(other, RPT_A, {IP_A, 1});
    for (const Bytes &b : Message())
        Feed(other, b, {IP_A, 1}, 1);
    CHECK_EQ(in.dmrds.size(), size_t(2));
    if (in.dmrds.size() != 2)
        return;
    const auto send = [&](CIpscMaster &m, uint32_t stream, Clock now)
    {
        for (SDmrd d : in.dmrds)
        {
            d.streamId = stream;
            m.SendDmrd(RPT_A, d, now);
        }
    };
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    send(m, 5, 9.0);
    CHECK(ev.cut == (Cut{{5, "the repeater is gone"}, {5, "the repeater is gone"}}));
    ev.cut.clear();
    Register(m, RPT_A, {IP_A, 1});
    // two messages, the second waits behind the first
    send(m, 6, 10.0);
    send(m, 7, 10.1);
    m.Maintenance(10.2);
    CHECK(!m.IsWaiting(6) && m.IsWaiting(7));
    CHECK(ev.cut.empty());
    SDmrd voice;
    voice.src = 1234567;
    voice.dst = 1234568;
    voice.unit = true;
    voice.frameType = 2;
    voice.dtypeVseq = 1;
    voice.slot = 1;      // the other slot
    m.SendDmrd(RPT_A, voice, 10.3);
    CHECK(ev.cut.empty() && m.IsWaiting(7));
    voice.slot = 2;
    m.SendDmrd(RPT_A, voice, 10.4);
    m.SendDmrd(RPT_A, voice, 10.5);
    CHECK(ev.cut == (Cut{{7, "voice on its timeslot"}}));
    CHECK(!m.IsWaiting(7));
    // the session ends
    ev.cut.clear();
    send(m, 8, 10.6);
    CHECK(m.IsWaiting(8));
    m.Drop(RPT_A, "dropped");
    CHECK(ev.cut == (Cut{{8, "the repeater is gone"}}));
    CHECK(!m.IsWaiting(8));
}

TEST(private_data_urfd_does_not_carry_is_dropped_with_debug)
{
    struct CDbg : CFake { std::vector<std::string> msgs; void Debug(const std::string &s) override { msgs.push_back(s); } };
    CDbg ev;
    CIpscMaster m(Cfg(), ev);
    Register(m, RPT_A, {IP_A, 1});
    for (const Bytes &b : Message())
        Feed(m, b, {IP_A, 1}, 1);
    CHECK(ev.dmrds.empty());
    CHECK_EQ(ev.msgs.size(), size_t(3));
    for (const std::string &t : ev.msgs)
        CHECK(t.find("0x84 from ") == 0 && t.find(" dropped") != std::string::npos);
}

// the data bit of the flags, dmrgo v2.0.8 ipsc (MIT, Copyright (c) 2023-2026 Jacob McSwain)
TEST(master_offers_data_only_when_it_carries_it)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    for (const bool on : {false, true})
    {
        m.SetCarriesData(on);
        ev.sent.clear();
        Register(m, RPT_A, {IP_A, 1});
        Feed(m, Req(MASTER_ALIVE_REQ, RPT_A), {IP_A, 1}, 1);
        size_t replies = 0;
        for (const SSent &s : ev.sent)
            if (s.pkt[0] == MASTER_REG_REPLY || s.pkt[0] == MASTER_ALIVE_REPLY)
            {
                replies++;
                CHECK_EQ(int(s.pkt[9]), on ? 0x0D : 0x05);
            }
        CHECK_EQ(replies, size_t(2));
    }
}

TEST(group_voice_to_dmrd)
{
    const auto lines = ReadLines("lateentry_ipsc_in.txt");
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    Register(m, RPT_A, {IP_A, 1});
    CHECK(lines[0].burst == VOICE_HEAD);
    for (size_t i = 0; i < 12 && i < lines.size(); i++)
        Feed(m, AsFrom(lines[i], RPT_A), {IP_A, 1}, 1);
    CHECK(ev.dmrds.size() >= 4);
    if (ev.dmrds.empty())
        return;
    const Bytes &raw = lines[0].raw;
    const uint32_t src = uint32_t(raw[6]) << 16 | raw[7] << 8 | raw[8];
    const uint32_t dst = uint32_t(raw[9]) << 16 | raw[10] << 8 | raw[11];
    for (const auto &d : ev.dmrds)
    {
        CHECK_EQ(d.src, src);
        CHECK_EQ(d.dst, dst);
        CHECK_EQ(int(d.slot), lines[0].ts);
        CHECK_EQ(d.rptr, RPT_A);
        CHECK(d.streamId != 0);
    }
}

TEST(senddmrd_reaches_only_that_repeater)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    const SAddr a{IP_A, 50000}, b{IP_B, 50001};
    Register(m, RPT_A, a);
    Register(m, RPT_B, b);
    ev.sent.clear();

    SDmrd d;
    d.src = 1234567;
    d.dst = 9001;
    d.rptr = RPT_A;
    d.slot = 1;
    d.streamId = 0x11223344;
    d.frameType = 2;   // data sync
    d.dtypeVseq = 1;   // voice header
    m.SendDmrd(RPT_A, d, 10.0);
    SDmrd v = d;
    for (int i = 0; i < 6; i++)
    {
        v.frameType = i == 0 ? 1 : 0;
        v.dtypeVseq = uint8_t(i);
        v.seq++;
        for (size_t k = 0; k < 19; k++)
            v.payload[k] = uint8_t(0x10 * i + k);
        m.SendDmrd(RPT_A, v, 10.0 + 0.06 * (i + 1));
    }
    for (int i = 0; i < 40; i++)
        m.Maintenance(10.0 + 0.06 * (i + 1));
    CHECK(ev.sent.size() >= 3);
    for (const auto &s : ev.sent)
        CHECK(s.to == a);
    // a session that does not exist takes nothing
    const size_t n = ev.sent.size();
    m.SendDmrd(999, d, 20.0);
    m.Maintenance(20.1);
    CHECK_EQ(ev.sent.size(), n);
}

TEST(downlink_follows_source_port)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    Register(m, RPT_A, {IP_A, 50000});
    Feed(m, Req(MASTER_ALIVE_REQ, RPT_A), {IP_A, 50099}, 1);   // NAT rebind, no new registration
    CHECK_EQ(int(m.Sessions()[0]->addr.port), 50099);
    ev.sent.clear();
    SDmrd d;
    d.src = 1234567;
    d.dst = 9001;
    d.slot = 1;
    d.streamId = 0x11223344;
    d.frameType = 2;
    d.dtypeVseq = 1;
    m.SendDmrd(RPT_A, d, 10.0);
    CHECK(ev.sent.size() >= 1);
    for (const auto &s : ev.sent)
        CHECK_EQ(int(s.to.port), 50099);
    // another IP does not move the session
    Feed(m, Req(MASTER_ALIVE_REQ, RPT_A), {IP_B, 7}, 2);
    CHECK_EQ(int(m.Sessions()[0]->addr.port), 50099);
}

TEST(debug_for_dropped_packets)
{
    struct CDbg : CFake { std::vector<std::string> msgs; void Debug(const std::string &s) override { msgs.push_back(s); } };
    CDbg ev;
    CIpscMaster m(Cfg(), ev);
    Feed(m, Req(XCMP_XNL, RPT_A, false), {IP_A, 1}, 0);
    Feed(m, Req(0x83, RPT_A, false), {IP_A, 1}, 0);
    CHECK_EQ(ev.msgs.size(), size_t(2));
    if (ev.msgs.size() == 2)
        CHECK(ev.msgs[1].find("0x83") != std::string::npos && ev.msgs[1].find("10.0.0.1:1") != std::string::npos);
}

TEST(master_id_change_removes_sessions)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    Register(m, RPT_A, {IP_A, 1});
    Register(m, RPT_B, {IP_B, 1});
    SIpscMasterConfig c = Cfg();
    c.masterId = 5;
    m.Reconfigure(c);
    CHECK_EQ(m.Sessions().size(), size_t(0));
    CHECK_EQ(ev.removed.size(), size_t(2));
    CHECK_EQ(ev.removed[0].why, std::string("reconfigured"));
}

TEST(drop_ends_session_and_it_registers_again)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    Register(m, RPT_A, {IP_A, 1});
    CHECK(!m.Drop(RPT_B, "admin"));
    CHECK(m.Drop(RPT_A, "admin"));
    CHECK_EQ(m.Sessions().size(), size_t(0));
    CHECK_EQ(ev.removed.size(), size_t(1));
    if (ev.removed.size() == 1)
    {
        CHECK_EQ(ev.removed[0].id, RPT_A);
        CHECK_EQ(ev.removed[0].why, std::string("admin"));
    }
    // its keep-alive is not answered, a new registration is a new session
    const size_t before = ev.sent.size();
    Feed(m, Req(MASTER_ALIVE_REQ, RPT_A), {IP_A, 1}, 1);
    CHECK_EQ(ev.sent.size(), before);
    Register(m, RPT_A, {IP_A, 1}, 2);
    CHECK_EQ(m.Sessions().size(), size_t(1));
    CHECK(!ev.regs.empty() && ev.regs.back().isNew);
}

// ---- colour code (deviation from ipsc_master.py: RYSEN reads none and sends colour code 1) ----

namespace
{
// the header of the lateentry capture on colour code cc, as repeater id sent it, with its own RTP time so that
// each one is a new call
Bytes HeaderOn(uint8_t cc, uint32_t id, uint8_t callSeq)
{
    const auto lines = ReadLines("lateentry_ipsc_in.txt");
    Bytes b = AsFrom(lines[0], id);
    b[5] = callSeq;
    b[51] = uint8_t(cc << 4 | 1);
    return b;
}

// a voice header DMRD of urfd for one repeater, a new stream each time
SDmrd OutHead(uint32_t id, uint32_t stream)
{
    SDmrd d;
    d.src = 1234567;
    d.dst = 9001;
    d.rptr = id;
    d.slot = 1;
    d.streamId = stream;
    d.frameType = 2;
    d.dtypeVseq = 1;
    return d;
}

// the slot type byte of the last VOICE_HEAD sent, -1 for none
int SentHeadSlotType(const CFake &ev)
{
    for (auto it = ev.sent.rbegin(); it != ev.sent.rend(); ++it)
        if (it->pkt.size() >= GV_HEAD_LEN && (it->pkt[0] == GROUP_VOICE || it->pkt[0] == PRIVATE_VOICE) &&
            it->pkt[GV_BURST_TYPE_OFF] == VOICE_HEAD)
            return it->pkt[51];
    return -1;
}

const SIpscSession *Sess(const CIpscMaster &m, uint32_t id)
{
    for (const auto *s : m.Sessions())
        if (s->peerId == id)
            return s;
    return nullptr;
}
}   // namespace

TEST(ipsc_colour_code_default_until_learned)
{
    CFake ev;
    SIpscMasterConfig c = Cfg();
    c.colourCode = 2;
    CIpscMaster m(c, ev);
    const SAddr a{IP_A, 50000};
    Register(m, RPT_A, a);
    const SIpscSession *s = Sess(m, RPT_A);
    CHECK(s != nullptr);
    if (!s)
        return;
    CHECK_EQ(s->colourCode, 2);
    CHECK_EQ(std::string(ColourSourceText(s->colourSource)), std::string("default"));
    m.SendDmrd(RPT_A, OutHead(RPT_A, 0x1001), 1.0);
    CHECK_EQ(SentHeadSlotType(ev), 0x21);

    // the repeater's header on colour code 3: learned at once, logged once
    Feed(m, HeaderOn(3, RPT_A, 0x10), a, 2.0);
    CHECK_EQ(s->colourCode, 3);
    CHECK_EQ(std::string(ColourSourceText(s->colourSource)), std::string("learned"));
    CHECK_EQ(ev.info.size(), size_t(1));
    if (!ev.info.empty())
        CHECK_EQ(ev.info[0], std::string("repeater 123456 is on colour code 3 (learned)"));
    Feed(m, HeaderOn(3, RPT_A, 0x10), a, 2.1);
    CHECK_EQ(ev.info.size(), size_t(1));
    m.SendDmrd(RPT_A, OutHead(RPT_A, 0x1002), 3.0);
    CHECK_EQ(SentHeadSlotType(ev), 0x31);

    // another repeater keeps the default: the colour code is per peer
    const SAddr b{IP_B, 50001};
    Register(m, RPT_B, b);
    m.SendDmrd(RPT_B, OutHead(RPT_B, 0x2001), 3.0);
    CHECK_EQ(SentHeadSlotType(ev), 0x21);

    // a re-registration from the same IP keeps the session and what it learned
    Register(m, RPT_A, {IP_A, 50002}, 4.0);
    CHECK_EQ(Sess(m, RPT_A)->colourCode, 3);
    // a new session starts from the default again
    Feed(m, Req(DE_REG_REQ, RPT_A, false), {IP_A, 50002}, 5.0);
    Register(m, RPT_A, a, 6.0);
    CHECK(Sess(m, RPT_A) && Sess(m, RPT_A)->colourCode == 2);
}

TEST(ipsc_colour_code_change_needs_two_clean_fields)
{
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    const SAddr a{IP_A, 50000};
    Register(m, RPT_A, a);
    const SIpscSession *s = Sess(m, RPT_A);
    if (!s)
        return;
    CHECK_EQ(s->colourCode, 1);
    Feed(m, HeaderOn(1, RPT_A, 0x10), a, 1.0);
    CHECK_EQ(std::string(ColourSourceText(s->colourSource)), std::string("learned"));
    CHECK(ev.info.empty());   // learned the colour code in use already: no line

    // a single field on another colour code changes nothing
    Feed(m, HeaderOn(6, RPT_A, 0x11), a, 2.0);
    CHECK_EQ(s->colourCode, 1);
    Feed(m, HeaderOn(1, RPT_A, 0x12), a, 3.0);
    Feed(m, HeaderOn(6, RPT_A, 0x13), a, 4.0);
    CHECK_EQ(s->colourCode, 1);
    // zeroed headers teach nothing and do not count
    for (const auto &l : ReadLines("parity_in.txt"))
        Feed(m, AsFrom(l, RPT_A), a, 4.5);
    CHECK_EQ(s->colourCode, 1);
    Feed(m, HeaderOn(6, RPT_A, 0x14), a, 5.0);
    CHECK_EQ(s->colourCode, 6);
    CHECK_EQ(ev.info.size(), size_t(1));

    // the synclost capture on colour code 1 back to 1 (two clean fields), and its stray field does not move it
    for (const auto &l : ReadLines("synclost_ipsc_in.txt"))
        Feed(m, AsFrom(l, RPT_A), a, 6.0);
    CHECK_EQ(s->colourCode, 1);
    CHECK_EQ(ev.info.size(), size_t(2));
}

TEST(ipsc_colour_code_configured_wins)
{
    CFake ev;
    SIpscMasterConfig c = Cfg();
    c.colourCodes[RPT_A] = 4;
    CIpscMaster m(c, ev);
    const SAddr a{IP_A, 50000};
    Register(m, RPT_A, a);
    const SIpscSession *s = Sess(m, RPT_A);
    if (!s)
        return;
    CHECK_EQ(s->colourCode, 4);
    CHECK_EQ(std::string(ColourSourceText(s->colourSource)), std::string("configured"));
    Feed(m, HeaderOn(3, RPT_A, 0x10), a, 1.0);
    CHECK_EQ(s->colourCode, 4);
    CHECK_EQ(ev.info.size(), size_t(1));
    if (!ev.info.empty())
        CHECK_EQ(ev.info[0], std::string("repeater 123456 transmits on colour code 3, configured 4 kept"));
    Feed(m, HeaderOn(3, RPT_A, 0x11), a, 2.0);
    CHECK_EQ(ev.info.size(), size_t(1));
    m.SendDmrd(RPT_A, OutHead(RPT_A, 0x1001), 3.0);
    CHECK_EQ(SentHeadSlotType(ev), 0x41);

    // a reload: without the override the learned value, then a new default for a repeater with nothing learned
    SIpscMasterConfig r = Cfg();
    r.colourCode = 7;
    m.Reconfigure(r);
    CHECK_EQ(s->colourCode, 3);
    CHECK_EQ(std::string(ColourSourceText(s->colourSource)), std::string("learned"));
    Register(m, RPT_B, {IP_B, 50001});
    CHECK_EQ(Sess(m, RPT_B)->colourCode, 7);
    r.colourCodes[RPT_B] = 9;
    m.Reconfigure(r);
    CHECK_EQ(Sess(m, RPT_B)->colourCode, 9);
    CHECK_EQ(std::string(ColourSourceText(Sess(m, RPT_B)->colourSource)), std::string("configured"));
    CHECK_EQ(m.Sessions().size(), size_t(2));   // no session ended
}

TEST(ipsc_colour_code_late_entry_needs_two_agreeing_embs)
{
    // a call entered late (no header) on colour code 3: the late-entry burst E, then F, A, B .. as the lateentry
    // capture has them, their EMB bytes on colour code 3
    const auto lines = ReadLines("lateentry_ipsc_in.txt");
    const uint8_t lcss[] = {1, 3, 3, 2, 0};
    auto recoloured = [&](size_t i, int pos) {
        Bytes b = AsFrom(lines[i], RPT_A);
        if (pos >= 1)
            b[31 + b[31]] = uint8_t(3 << 4 | lcss[pos - 1] << 1);
        return b;
    };
    CFake ev;
    CIpscMaster m(Cfg(), ev);
    const SAddr a{IP_A, 50000};
    Register(m, RPT_A, a);
    const SIpscSession *s = Sess(m, RPT_A);
    if (!s)
        return;
    // lines 14 (E with the voice LC repeat) and 15 (F): the first clean EMB is only pending
    Feed(m, recoloured(14, 4), a, 1.0);
    CHECK(!ev.dmrds.empty());   // the stream was entered
    CHECK(!s->learnedColourCode);
    CHECK(s->pendingColourCode == uint8_t(3));
    CHECK_EQ(s->colourCode, 1);
    CHECK(ev.info.empty());
    // the next clean EMB agrees: learned
    Feed(m, recoloured(15, 5), a, 1.06);
    CHECK(s->learnedColourCode == uint8_t(3));
    CHECK_EQ(s->colourCode, 3);
    CHECK_EQ(ev.info.size(), size_t(1));

    // a fresh session: one stray EMB (colour code 0 at burst D, as the synclost capture shows) teaches nothing
    CFake ev2;
    CIpscMaster m2(Cfg(), ev2);
    Register(m2, RPT_A, a);
    Feed(m2, recoloured(14, 4), a, 1.0);         // E on 3: pending
    Bytes stray = AsFrom(lines[15], RPT_A);     // F
    stray[31 + stray[31]] = 0x00;               // zero: no field at all
    Feed(m2, stray, a, 1.06);
    Bytes b = AsFrom(lines[17], RPT_A);         // B of the next superframe (A at line 16)
    Feed(m2, AsFrom(lines[16], RPT_A), a, 1.12);
    b[31 + b[31]] = uint8_t(0 << 4 | 1 << 1);   // a stray CC 0 replaces the pending 3
    Feed(m2, b, a, 1.18);
    const SIpscSession *s2 = Sess(m2, RPT_A);
    CHECK(s2 && !s2->learnedColourCode);
    CHECK(s2 && s2->colourCode == 1);
    CHECK(ev2.info.empty());
}
