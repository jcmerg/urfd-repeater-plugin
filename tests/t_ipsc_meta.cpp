// IPSC peer status from a registration packet and its display fields
#include "tests/check.h"
#include "ipsc/IpscConst.h"
#include "ipsc/IpscPeerMeta.h"

using namespace RPT_NS;

// RYSEN tests/test_ipsc_peer_meta.py: MASTER_REG_REQ from a repeater with ID 123456
static const uint8_t kReg[] = {0x90, 0x00, 0x01, 0xE2, 0x40, 0x6a, 0x00, 0x00, 0x00, 0x05, 0x04, 0x02, 0x04, 0x01};

TEST(peer_meta_from_reg)
{
    SIpscPeerStatus s;
    CHECK(ParseIpscPeerStatus(kReg, sizeof kReg, s));
    CHECK_EQ(s.mode, 0x6A);
    CHECK((s.flags == std::array<uint8_t, 4>{0, 0, 0, 5}));
    CHECK((s.protocol == std::array<uint8_t, 4>{4, 2, 4, 1}));

    auto f = IpscPeerDisplayFields(s);
    CHECK(f["SOFTWARE_ID"].find("Motorola") != std::string::npos);
    CHECK(f["PACKAGE_ID"].find("IPSC") != std::string::npos);
    CHECK(f["DESCRIPTION"].find("Digital") != std::string::npos);
    CHECK_EQ(f["DESCRIPTION"], std::string("Digital TS1:IPSC TS2:IPSC").substr(0, 19));
    CHECK_EQ(f["DESCRIPTION"].size(), 19u);
    CHECK_EQ(f["SOFTWARE_ID"].size(), 40u);
    CHECK_EQ(f["SOFTWARE_ID"], std::string("Motorola IPSC 04.02.04.01 (data)").append(8, ' '));
    CHECK_EQ(f["PACKAGE_ID"], std::string("Motorola IPSC Repeater").append(18, ' '));
    CHECK_EQ(f["SLOTS"], std::string("2"));
    CHECK_EQ(f["IPSC_FLAGS"], std::string("\0\0\0\5", 4));
    CHECK_EQ(f["IPSC_PROTOCOL"], std::string("\4\2\4\1", 4));
}

TEST(peer_meta_short)
{
    SIpscPeerStatus s;
    CHECK(!ParseIpscPeerStatus(kReg, 5, s));
    CHECK(ParseIpscPeerStatus(kReg, 6, s));   // mode only: flags and protocol zero
    CHECK_EQ(s.mode, 0x6A);
    CHECK((s.flags == std::array<uint8_t, 4>{0, 0, 0, 0}));
    CHECK((s.protocol == std::array<uint8_t, 4>{0, 0, 0, 0}));
}

TEST(const_values)
{
    CHECK_EQ(GROUP_VOICE, 0x80);
    CHECK_EQ(MASTER_REG_REQ, 0x90);
    CHECK_EQ(AUTH_DIGEST_LEN, 10);
    CHECK_EQ(JITTER_BUFFER_DEPTH, 2);
    CHECK(OUTBOUND_GAP_TIMEOUT_S == 1.6);
    CHECK(SLOT_INTERVAL_S == 0.060);
}

TEST(peer_mode_text_uncut)
{
    CHECK_EQ(IpscPeerModeText(0x6A), std::string("Digital TS1:IPSC TS2:IPSC"));
    CHECK_EQ(IpscPeerModeText(0x00), std::string("None TS1:disabled TS2:disabled"));
}
