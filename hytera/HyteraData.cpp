// Hytera IP Multi-Site data (SMS, private and to a group) <-> DMRD
//
// Port of the data half of RYSEN hytera_voice.py HyteraVoiceTranslator (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#include "hytera/HyteraData.h"

#include "core/ColourCode.h"
#include "hytera/HyteraConst.h"
#include "hytera/HyteraVoice.h"
#include "hytera/HyteraWire.h"

RPT_NS_BEGIN

namespace
{
constexpr uint8_t PACKET_MEDIA = 0x01;
}

CHyteraData::CHyteraData() : m_Rng(std::random_device{}())
{
}

std::optional<SDmrd> CHyteraData::Translate(const uint8_t *p, size_t n, uint32_t peerId, Clock now)
{
    if (n != MEDIA_MIN_LEN)
        return std::nullopt;
    const auto ts = MediaTimeslot(p, n);
    const auto slotDtype = DataSlotDtype(*MediaSlotType(p, n));
    if (!ts || !slotDtype)
        return std::nullopt;
    const auto ids = *MediaRadioIds(p, n);
    const bool unit = *MediaCallType(p, n) == CALL_PRIVATE;
    const uint8_t seq = p[MEDIA_SEQUENCE_OFFSET];
    SIn &in = m_In[*ts];
    // deviation from hytera_voice.py: a stream ends also after OUTBOUND_GAP_TIMEOUT_S without a burst
    const bool sameCall = in.stream && in.unit == unit && in.src == ids.first && in.dst == ids.second &&
                          now < in.last + OUTBOUND_GAP_TIMEOUT_S;
    if (sameCall && in.seq == seq)
        return std::nullopt;

    SDmrd d;
    d.payload = *HyteraPayloadToDmrd(p + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN);
    const uint8_t type = Golay2087Decode(BurstSlotType(d.payload.data())).data & 0x0F;
    d.dtypeVseq = IsDataType(type) ? type : *slotDtype;
    // a message has no terminator: a preamble behind a header or blocks begins the next one. deviation from
    // hytera_voice.py: a header behind blocks does so too
    const bool header = d.dtypeVseq == DT_DATA_HEADER, block = d.dtypeVseq == DT_RATE_12 || d.dtypeVseq == DT_RATE_34;
    const bool lastBlock = in.lastType == DT_RATE_12 || in.lastType == DT_RATE_34;
    if (!sameCall || (!header && !block && in.lastType != DT_CSBK) || (header && lastBlock))
        in.stream = uint32_t(m_Rng()) | 1;
    in.unit = unit;
    in.src = ids.first;
    in.dst = ids.second;
    in.seq = seq;
    in.lastType = d.dtypeVseq;
    in.last = now;

    // urfd's DMRDs are on colour code 1
    SetBurstSlotType(d.payload.data(), 1, d.dtypeVseq);
    d.seq = m_Seq++;
    d.src = ids.first;
    d.dst = ids.second;
    d.rptr = peerId;
    d.slot = *ts;
    d.unit = unit;
    d.frameType = 2;
    d.streamId = in.stream;
    d.rssi = HyteraUplinkRssi(p, n);
    return d;
}

Bytes CHyteraData::Encode(const SDmrd &d, uint8_t cc, uint8_t quality)
{
    const uint8_t ts = d.slot == 2 ? 2 : 1;
    SOut &out = m_Out[ts];
    // deviation from hytera_voice.py: no joining of streams, urfd gives a message one
    if (out.stream != d.streamId)
        out = {d.streamId, 0};
    const uint16_t slotType = d.dtypeVseq == DT_CSBK ? SLOT_DATA_CSBK : d.dtypeVseq == DT_DATA_HEADER ? SLOT_DATA_HEADER
                            : d.dtypeVseq == DT_RATE_12 ? SLOT_DATA_BLOCK : SLOT_DATA_BLOCK_34;
    // deviation from hytera_voice.py: the slot type carries the repeater's colour code (RYSEN passes urfd's 1)
    auto burst = d.payload;
    SetBurstSlotType(burst.data(), cc, d.dtypeVseq);
    return BuildHyteraMedia(out.seq++, ts, PACKET_MEDIA, slotType, d.src, d.dst,
                            *DmrdPayloadToHytera(burst.data(), burst.size(), quality), false, d.unit, cc);
}

RPT_NS_END
