#include "tests/check.h"

#include "core/Dmrd.h"

using namespace RPT_NS;

TEST(dmrd_roundtrip)
{
    SDmrd d;
    d.seq = 7;
    d.src = 1234567;
    d.dst = 9001;
    d.rptr = 123456;
    d.slot = 2;
    d.unit = false;
    d.frameType = 1;
    d.dtypeVseq = 0;
    d.streamId = 0x01020304;
    for (size_t i = 0; i < d.payload.size(); i++)
        d.payload[i] = uint8_t(i * 3 + 1);
    d.ber = 5;
    d.rssi = 90;

    const Bytes b = BuildDmrd(d);
    CHECK_EQ(b.size(), size_t(55));
    CHECK_EQ(b[15], 0x90);
    SDmrd e;
    CHECK(ParseDmrd(b.data(), b.size(), e));
    CHECK_EQ(e.seq, d.seq);
    CHECK_EQ(e.src, d.src);
    CHECK_EQ(e.dst, d.dst);
    CHECK_EQ(e.rptr, d.rptr);
    CHECK_EQ(e.slot, d.slot);
    CHECK_EQ(e.unit, d.unit);
    CHECK_EQ(e.frameType, d.frameType);
    CHECK_EQ(e.dtypeVseq, d.dtypeVseq);
    CHECK_EQ(e.streamId, d.streamId);
    CHECK_EQ(e.payload, d.payload);
    CHECK_EQ(e.ber, d.ber);
    CHECK_EQ(e.rssi, d.rssi);
}

TEST(dmrd_parses_rysen_bits)
{
    SDmrd d;
    Bytes b = BuildDmrd(d);
    b[15] = 0xE1;
    SDmrd e;
    CHECK(ParseDmrd(b.data(), b.size(), e));
    CHECK_EQ(e.slot, 2);
    CHECK(e.unit);
    CHECK_EQ(e.frameType, 2);
    CHECK_EQ(e.dtypeVseq, 1);
}

TEST(dmrd_rejects_bad_input)
{
    SDmrd d, e;
    Bytes b = BuildDmrd(d);
    CHECK(!ParseDmrd(b.data(), 52, e));
    b[0] = 'X';
    CHECK(!ParseDmrd(b.data(), b.size(), e));
    b[0] = 'D';
    CHECK(ParseDmrd(b.data(), 53, e));      // without BER and RSSI
    CHECK_EQ(e.ber, 0);
    CHECK_EQ(e.rssi, 0);
}
