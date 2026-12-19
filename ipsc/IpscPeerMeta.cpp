// IPSC peer metadata. Port of RYSEN ipsc_peer_meta.py (RYSEN 4af599c).
// Copyright (C) 2026 Shane Daley, M0VUB; GPLv3 or later.
#include "ipsc/IpscPeerMeta.h"

#include <algorithm>
#include <cstdio>

RPT_NS_BEGIN

static const char *SlotLabel(unsigned v)
{
    static const char *l[] = {"disabled", "local", "IPSC", "reserved"};
    return l[v & 3];
}

static const char *SignalingLabel(unsigned v)
{
    static const char *l[] = {"none", "analog", "digital", "mixed"};
    return l[v & 3];
}

static const char *ProtocolTypeLabel(unsigned v)
{
    switch (v)
    {
    case 1: return "IPSC";
    case 2: return "Capacity+";
    case 3: return "Application";
    case 4: return "Linked Capacity+";
    default: return "IPSC";
    }
}

static std::string Pad(std::string t, size_t len)
{
    t.resize(len, ' ');   // ljust(len)[:len]
    return t;
}

static std::string Hex2(uint8_t b)
{
    char h[3];
    std::snprintf(h, sizeof h, "%02x", b);
    return h;
}

bool ParseIpscPeerStatus(const uint8_t *p, size_t n, SIpscPeerStatus &out, size_t offset)
{
    if (n < offset + 1)
    {
        return false;
    }
    const uint8_t *body = p + offset;
    size_t bn = n - offset;
    SIpscPeerStatus s;
    s.mode = body[0];
    if (bn >= 5)
    {
        std::copy(body + 1, body + 5, s.flags.begin());
    }
    if (bn >= 9)
    {
        std::copy(body + 5, body + 9, s.protocol.begin());
    }
    out = s;
    return true;
}

std::string IpscPeerModeText(uint8_t mode)
{
    std::string sig = SignalingLabel((mode >> 4) & 3);
    sig[0] = char(sig[0] - 'a' + 'A');   // capitalize()
    return sig + " TS1:" + SlotLabel((mode >> 2) & 3) + " TS2:" + SlotLabel(mode & 3);
}

std::map<std::string, std::string> IpscPeerDisplayFields(const SIpscPeerStatus &s)
{
    unsigned slot1 = (s.mode >> 2) & 3, slot2 = s.mode & 3;
    std::string modeDesc = IpscPeerModeText(s.mode);

    std::string protoType = ProtocolTypeLabel((s.protocol[0] >> 2) & 0x3F);
    std::string protoVer = Hex2(s.protocol[0]) + "." + Hex2(s.protocol[1]) + "." + Hex2(s.protocol[2]) + "." + Hex2(s.protocol[3]);

    std::string caps;
    auto cap = [&caps](bool on, const char *name) { if (on) { caps += caps.empty() ? "" : ", "; caps += name; } };
    cap(s.flags[3] & 0x08, "voice");
    cap(s.flags[3] & 0x04, "data");
    cap(s.flags[3] & 0x10, "auth");
    cap(s.flags[3] & 0x80, "XNL");
    cap(s.flags[2] & 0x80, "CSBK");
    cap(s.flags[2] & 0x40, "RPTMon");
    if (caps.empty())
    {
        caps = "standard";
    }

    std::string software = "Motorola " + protoType + " " + protoVer + " (" + caps + ")";

    int slotCount = (slot1 != 0) + (slot2 != 0);

    std::map<std::string, std::string> f;
    f["DESCRIPTION"] = Pad(modeDesc, 19);
    f["SOFTWARE_ID"] = Pad(software, 40);
    f["PACKAGE_ID"] = Pad("Motorola IPSC Repeater", 40);
    f["SLOTS"] = Pad(std::to_string(std::max(slotCount, 1)), 1);
    f["IPSC_FLAGS"] = std::string(s.flags.begin(), s.flags.end());
    f["IPSC_PROTOCOL"] = std::string(s.protocol.begin(), s.protocol.end());
    return f;
}

RPT_NS_END
