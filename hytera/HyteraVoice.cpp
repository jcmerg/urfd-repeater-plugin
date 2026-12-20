// Hytera IP Multi-Site voice <-> DMRD translation, both directions
//
// Port of RYSEN hytera_voice.py (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
//
// deviation from hytera_voice.py: SMS and data are not translated in either direction (a non-goal); inbound
// data slot types are dropped, outbound data DMRDs give nothing. The pacer (HyteraOutboundPacer) lives elsewhere.
#include "hytera/HyteraVoice.h"

#include <algorithm>
#include <iterator>
#include <utility>

#include "core/Bptc.h"
#include "core/ColourCode.h"
#include "hytera/HyteraConst.h"
#include "hytera/HyteraWire.h"

RPT_NS_BEGIN

namespace
{

constexpr size_t DMRD_PAYLOAD_LEN = 33;
constexpr size_t PAYLOAD_QUALITY_OFFSET = 32;   // in Hytera's 34-byte form

// DMRD byte 15: frame type (bits 4..5) and data type of a data sync frame
constexpr uint8_t HBPF_VOICE = 0x0;
constexpr uint8_t HBPF_VOICE_SYNC = 0x1;
constexpr uint8_t HBPF_DATA_SYNC = 0x2;
constexpr uint8_t HBPF_SLT_VHEAD = 0x1;
constexpr uint8_t HBPF_SLT_VTERM = 0x2;

// media packet types the master sends (byte 8)
constexpr uint8_t PACKET_MEDIA = 0x01;
constexpr uint8_t PACKET_CALL_START = 0x02;
constexpr uint8_t PACKET_TERMINATOR = 0x03;

// envelope prefixes of the IPSC2 downlink: zero for the 1111 header, EEEE1111 for burst E (BBBB), 5A5A5A5A otherwise
constexpr std::array<uint8_t, 4> PREFIX_HEADER = {0x00, 0x00, 0x00, 0x00};
constexpr std::array<uint8_t, 4> PREFIX_VOICE_E = {0xee, 0xee, 0x11, 0x11};
constexpr std::array<uint8_t, 4> PREFIX_DEFAULT = {0x5a, 0x5a, 0x5a, 0x5a};
constexpr size_t PREFIX_LEN = 4;
constexpr size_t OUT_SEQ_LEN = 4;   // little endian at MEDIA_SEQUENCE_OFFSET
constexpr size_t WIRE_ID_LEN = 4;
constexpr size_t SLOT_FIELDS_LEN = 6;   // colour code and frame type words, 20..26
constexpr size_t COLOUR_CODE_FIELD_LEN = 2;   // at MEDIA_COLOR_CODE_OFFSET

// FLCO of the full LC of a synthesized terminator
constexpr uint8_t FLCO_GROUP = 0x00;
constexpr uint8_t FLCO_PRIVATE = 0x03;
constexpr uint8_t LC_DATA_TYPE_HEADER = 1;
constexpr uint8_t LC_DATA_TYPE_TERMINATOR = 2;

// the 48 bit field between the AMBE halves of a voice burst: EMB (8 bits), embedded LC fragment (32), EMB (8)
constexpr int EMB_FIRST_BIT = 108;
constexpr int EMB_LC_BIT = 116;
constexpr int EMB_LAST_BIT = 148;
// LCSS of the EMB of bursts B..E: first, continuation, continuation, last (as ipsc/IpscVoice.cpp)
const uint8_t LCSS_B_TO_E[4] = {1, 3, 3, 2};
constexpr uint8_t LCSS_F = 0;   // single fragment or none

bool GetBit(const uint8_t *p, int i) { return (p[i / 8] >> (7 - i % 8)) & 1; }
void SetBit(uint8_t *p, int i, bool v)
{
    const uint8_t m = uint8_t(0x80 >> (i % 8));
    if (v)
        p[i / 8] |= m;
    else
        p[i / 8] &= uint8_t(~m);
}
void PutBits(uint8_t *dst, int at, const uint8_t *src, int nbits)
{
    for (int i = 0; i < nbits; i++)
        SetBit(dst, at + i, GetBit(src, i));
}

// no embedded LC in the burst: its 32 LC bits are all zero (urfd leaves every other superframe so)
bool NullEmbeddedLc(const std::array<uint8_t, 33> &burst)
{
    for (int i = 0; i < 32; i++)
        if (GetBit(burst.data(), EMB_LC_BIT + i))
            return false;
    return true;
}

// FLCO, FID, service options, destination, source
std::array<uint8_t, 9> VoiceLc(bool privateCall, uint32_t dst, uint32_t src)
{
    return {privateCall ? FLCO_PRIVATE : FLCO_GROUP, 0x00, 0x00, uint8_t(dst >> 16), uint8_t(dst >> 8), uint8_t(dst),
            uint8_t(src >> 16), uint8_t(src >> 8), uint8_t(src)};
}

// Hytera burst marker of each DMRD voice data type 0..5 (OUTBOUND_SLOT_TYPE)
std::optional<uint16_t> OutboundSlotType(uint8_t dtype)
{
    static const uint16_t slots[] = {SLOT_VOICE_A, SLOT_VOICE_B, SLOT_VOICE_C, SLOT_VOICE_D, SLOT_VOICE_E, SLOT_VOICE_F};
    if (dtype >= sizeof slots / sizeof slots[0])
        return std::nullopt;
    return slots[dtype];
}

// the ID in the upper 24 bits of a 32-bit little endian word
void PutWireId(uint8_t *p, uint32_t id)
{
    const uint32_t v = id << 8;
    for (size_t i = 0; i < WIRE_ID_LEN; i++)
        p[i] = uint8_t(v >> (8 * i));
}

// the capture-validated EEEE call start payload: 6 zero bytes, dst and src big endian with a zero after each byte
std::array<uint8_t, 34> SyncPayload(uint32_t src, uint32_t dst)
{
    std::array<uint8_t, 34> out{};
    const uint8_t ids[] = {uint8_t(dst >> 16), uint8_t(dst >> 8), uint8_t(dst), uint8_t(src >> 16), uint8_t(src >> 8), uint8_t(src)};
    size_t at = 6;
    for (uint8_t b : ids)
    {
        out[at] = b;
        at += 2;
    }
    return out;
}

} // namespace

std::optional<std::array<uint8_t, 33>> HyteraPayloadToDmrd(const uint8_t *p, size_t n)
{
    if (n != MEDIA_PAYLOAD_LEN)
        return std::nullopt;
    std::array<uint8_t, 33> out{};
    for (size_t i = 0; i < DMRD_PAYLOAD_LEN; i++)
        out[i] = p[i ^ 1];
    return out;
}

std::optional<std::array<uint8_t, 34>> DmrdPayloadToHytera(const uint8_t *p, size_t n, uint8_t quality)
{
    if (n != DMRD_PAYLOAD_LEN)
        return std::nullopt;
    std::array<uint8_t, 34> out{};
    for (size_t i = 0; i < PAYLOAD_QUALITY_OFFSET; i++)
        out[i] = p[i ^ 1];
    out[PAYLOAD_QUALITY_OFFSET] = quality;
    out[PAYLOAD_QUALITY_OFFSET + 1] = p[PAYLOAD_QUALITY_OFFSET];
    return out;
}

uint8_t HyteraUplinkRssi(const uint8_t *p, size_t n)
{
    const size_t off = MEDIA_PAYLOAD_OFFSET + PAYLOAD_QUALITY_OFFSET;
    return n > off ? p[off] : 0;
}

std::optional<uint8_t> InboundColourCode(const uint8_t *p, size_t n)
{
    if (n != MEDIA_MIN_LEN)
        return std::nullopt;
    const uint16_t slotType = uint16_t(p[MEDIA_SLOT_TYPE_OFFSET] << 8 | p[MEDIA_SLOT_TYPE_OFFSET + 1]);
    const auto burst = *HyteraPayloadToDmrd(p + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN);
    // all zero is a codeword (colour code 0) of both codes, and what a zeroed burst carries: no evidence
    const bool header = slotType == SLOT_VOICE_LC_HEADER, terminator = slotType == SLOT_VOICE_LC_TERMINATOR;
    if ((header || terminator) && BurstSlotType(burst.data()) == 0)
        return std::nullopt;
    if (header)
        return SlotTypeColourCode(burst.data(), LC_DATA_TYPE_HEADER);
    if (terminator)
        return SlotTypeColourCode(burst.data(), LC_DATA_TYPE_TERMINATOR);
    const auto dtype = VoiceSlotDtype(slotType);
    if (dtype && *dtype >= 1 && BurstEmb(burst.data()) != 0)
        return EmbColourCode(burst.data());
    return std::nullopt;
}

CHyteraVoice::CHyteraVoice(uint32_t peerId, StreamFactory f)
    : m_PeerId(peerId), m_StreamFactory(std::move(f)), m_Rng(std::random_device{}())
{
}

void CHyteraVoice::SetPeerId(uint32_t peerId)
{
    m_PeerId = peerId;
}

void CHyteraVoice::SetColourCode(uint8_t cc)
{
    if (cc <= 15)
        m_ColourCode = cc;
}

void CHyteraVoice::Reset()
{
    m_In = {};
    m_DmrdSeq = 0;
    m_Out = {};
}

std::optional<uint32_t> CHyteraVoice::NewStreamId()
{
    uint32_t id;
    if (m_StreamFactory)
        id = m_StreamFactory();
    else
        do
            id = uint32_t(m_Rng());   // os.urandom(4)
        while (id == 0);
    if (id == 0)
        return std::nullopt;
    return id;
}

CHyteraVoice::STranslated CHyteraVoice::Translate(const uint8_t *p, size_t n)
{
    auto drop = [](EDrop why) { STranslated r; r.drop = why; return r; };

    // only the field-validated 72-byte form
    if (n != MEDIA_MIN_LEN)
        return drop(EDrop::BAD_LENGTH);
    const uint8_t callType = *MediaCallType(p, n);
    if (callType != CALL_GROUP && callType != CALL_PRIVATE)
        return drop(EDrop::UNKNOWN_CALL_TYPE);
    const auto tsOpt = MediaTimeslot(p, n);
    if (!tsOpt)
        return drop(EDrop::UNKNOWN_SLOT);
    const uint8_t ts = *tsOpt;
    const uint16_t slotType = *MediaSlotType(p, n);
    if (slotType == SLOT_WAKEUP || slotType == SLOT_HYTERA_SYNC)
        return drop(EDrop::CONTROL);
    // deviation from hytera_voice.py: data slot types are dropped (SMS and data are a non-goal); RYSEN translates
    // them. Checked before the wire sequence, so data leaves the slot's voice state untouched.
    if (IsDataSlot(slotType))
        return drop(EDrop::DATA);
    const auto voiceDtype = VoiceSlotDtype(slotType);
    if (slotType != SLOT_VOICE_LC_HEADER && slotType != SLOT_VOICE_LC_TERMINATOR && !voiceDtype)
        return drop(EDrop::UNKNOWN_SLOT);

    SInSlot &slot = m_In[ts];
    const uint8_t wireSeq = p[MEDIA_SEQUENCE_OFFSET];
    // deviation from hytera_voice.py: RYSEN compares only for equality. Here the step from the slot's last
    // packet, modulo 256, also marks a call boundary: over INBOUND_SEQ_GAP (a jump, or an older packet) is a gap.
    // A wrap from 0xff to 0x00 is a step of 1.
    bool gap = false;
    if (slot.lastSeq)
    {
        const uint8_t delta = uint8_t(wireSeq - *slot.lastSeq);
        if (delta == 0)
            return drop(EDrop::DUPLICATE);
        gap = delta > INBOUND_SEQ_GAP;
    }

    const auto ids = *MediaRadioIds(p, n);
    const SCallKey key{ids.first, ids.second, callType};
    const bool sameCall = slot.stream && slot.call == key;

    uint8_t frameType, dtype;
    bool openStream = false;
    if (slotType == SLOT_VOICE_LC_HEADER)
    {
        // deviation from hytera_voice.py: a header after voice of the same call (a new over whose terminator was
        // lost) or after a wire sequence gap opens a new stream; RYSEN keeps the stream for any header of the
        // same call key. A repeated header right after the first continues it, as in RYSEN.
        openStream = !sameCall || slot.voiceSinceHeader || gap;
        frameType = HBPF_DATA_SYNC;
        dtype = HBPF_SLT_VHEAD;
    }
    else if (slotType == SLOT_VOICE_LC_TERMINATOR)
    {
        if (!sameCall)
            return drop(EDrop::NO_STREAM);
        frameType = HBPF_DATA_SYNC;
        dtype = HBPF_SLT_VTERM;
    }
    else
    {
        // deviation from hytera_voice.py: a voice burst without the open stream of its call, or after a wire
        // sequence gap, opens a new stream (late entry; urfd opens the call at its first voice). RYSEN drops it.
        openStream = !sameCall || gap;
        frameType = slotType == SLOT_VOICE_A ? HBPF_VOICE_SYNC : HBPF_VOICE;
        dtype = *voiceDtype;
    }

    if (openStream)
    {
        const auto id = NewStreamId();
        if (!id)
            return drop(EDrop::NO_STREAM_ID);
        slot.stream = id;
        slot.call = key;
        slot.voiceSinceHeader = false;
    }

    SDmrd d;
    d.seq = m_DmrdSeq;
    d.src = key.src;
    d.dst = key.dst;
    d.rptr = m_PeerId;
    d.slot = ts;
    d.unit = callType == CALL_PRIVATE;
    d.frameType = frameType;
    d.dtypeVseq = dtype;
    d.streamId = *slot.stream;
    d.payload = *HyteraPayloadToDmrd(p + MEDIA_PAYLOAD_OFFSET, MEDIA_PAYLOAD_LEN);
    d.ber = 0;
    d.rssi = HyteraUplinkRssi(p, n);

    m_DmrdSeq = uint8_t(m_DmrdSeq + 1);
    slot.lastSeq = wireSeq;
    if (slotType == SLOT_VOICE_LC_HEADER)
        slot.voiceSinceHeader = false;
    else if (slotType == SLOT_VOICE_LC_TERMINATOR)
    {
        slot.stream.reset();
        slot.call = {};
        slot.voiceSinceHeader = false;
    }
    else
        slot.voiceSinceHeader = true;

    STranslated r;
    r.dmrd = d;
    return r;
}

Bytes CHyteraVoice::BuildOutbound(uint8_t ts, uint8_t packetType, uint16_t slotType, uint32_t src, uint32_t dst,
                                  const std::array<uint8_t, 34> &payload, bool callStart, bool privateCall,
                                  uint8_t colourCode) const
{
    Bytes b(MEDIA_MIN_LEN, 0);
    const std::array<uint8_t, 4> &prefix =
        slotType == SLOT_VOICE_E ? PREFIX_VOICE_E : slotType == SLOT_VOICE_LC_HEADER ? PREFIX_HEADER : PREFIX_DEFAULT;
    std::copy(prefix.begin(), prefix.end(), b.begin());
    static_assert(PREFIX_LEN == MEDIA_SEQUENCE_OFFSET, "the envelope prefix ends at the sequence");
    for (size_t i = 0; i < OUT_SEQ_LEN; i++)
        b[MEDIA_SEQUENCE_OFFSET + i] = uint8_t(m_Out[ts].seq >> (8 * i));
    // IPSC2 master-to-repeater traffic uses packet types 01/02/03 on both slots
    b[MEDIA_PACKET_TYPE_OFFSET] = packetType;
    const uint8_t routing[] = {0x00, 0x05, 0x01, ts, 0x00, 0x00, 0x00};   // 9..16
    std::copy(std::begin(routing), std::end(routing), b.begin() + MEDIA_PACKET_TYPE_OFFSET + 1);
    const auto &tsMarker = ts == 1 ? TIMESLOT_1 : TIMESLOT_2;
    std::copy(tsMarker.begin(), tsMarker.end(), b.begin() + MEDIA_TIMESLOT_OFFSET);
    b[MEDIA_SLOT_TYPE_OFFSET] = uint8_t(slotType >> 8);
    b[MEDIA_SLOT_TYPE_OFFSET + 1] = uint8_t(slotType);
    if (slotType != SLOT_VOICE_LC_TERMINATOR)
    {
        // deviation from hytera_voice.py: the colour code field holds the repeater's colour code in each nibble
        // (RYSEN writes a constant 1111). The captures show it so: normal_ts1.hex (RD985, slot types on colour code
        // 1) has 1111, hr1065_hmtp.hex (HR1065, colour code 5) has 5555
        uint8_t *f = &b[MEDIA_COLOR_CODE_OFFSET];
        const uint8_t cc = uint8_t(colourCode << 4 | colourCode);
        static_assert(COLOUR_CODE_FIELD_LEN == 2, "two bytes of colour code");
        const uint8_t fields[SLOT_FIELDS_LEN] = {cc, cc, uint8_t(callStart ? 0x11 : 0x00), uint8_t(callStart ? 0x11 : 0x00),
                                                 uint8_t(callStart ? 0x00 : 0x10), 0x00};
        std::copy(std::begin(fields), std::end(fields), f);
    }
    std::copy(payload.begin(), payload.end(), b.begin() + MEDIA_PAYLOAD_OFFSET);
    b[MEDIA_CALL_TYPE_OFFSET] = privateCall ? CALL_PRIVATE : CALL_GROUP;
    PutWireId(&b[MEDIA_DESTINATION_OFFSET], dst);
    PutWireId(&b[MEDIA_SOURCE_OFFSET], src);
    return b;
}

CHyteraVoice::SEncoded CHyteraVoice::Emit(uint8_t ts, uint8_t packetType, uint16_t slotType, uint32_t src, uint32_t dst,
                                          const std::array<uint8_t, 34> &payload, bool callStart, bool privateCall,
                                          bool paced)
{
    SEncoded e{ts, BuildOutbound(ts, packetType, slotType, src, dst, payload, callStart, privateCall, m_Out[ts].cc),
               paced};
    m_Out[ts].seq++;
    m_Out[ts].lastSrc = src;
    m_Out[ts].lastDst = dst;
    return e;
}

void CHyteraVoice::CloseOut(uint8_t ts)
{
    // the next stream's first packet starts the wire sequence at 0 again
    m_Out[ts] = {};
}

std::optional<CHyteraVoice::SEncoded> CHyteraVoice::Encode(const SDmrd &d, uint8_t quality)
{
    const uint8_t ts = d.slot == 2 ? 2 : 1;
    SOutSlot &out = m_Out[ts];
    const uint32_t stream = d.streamId;

    if (d.frameType == HBPF_DATA_SYNC && d.dtypeVseq == HBPF_SLT_VHEAD)
    {
        if (out.stream == stream)
            return std::nullopt;   // repeated header
        out.stream = stream;
        out.seq = 0;
        out.privateCall = d.unit;
        out.cc = m_ColourCode;   // a change during the call holds from the next stream on
        // deviation from hytera_voice.py: the slot type carries the repeater's colour code (RYSEN passes urfd's 1)
        auto burst = d.payload;
        SetBurstSlotType(burst.data(), out.cc, LC_DATA_TYPE_HEADER);
        return Emit(ts, PACKET_MEDIA, SLOT_VOICE_LC_HEADER, d.src, d.dst,
                    *DmrdPayloadToHytera(burst.data(), burst.size(), quality), false, d.unit, false);
    }

    if (d.frameType == HBPF_VOICE || d.frameType == HBPF_VOICE_SYNC)
    {
        const auto slotType = OutboundSlotType(d.dtypeVseq);
        if (!slotType || stream == 0)
            return std::nullopt;
        if (out.stream != stream)
        {
            // deviation from hytera_voice.py: no late join (urfd has no such signal). A stream without its header
            // always takes the headerless path: an EEEE call start, and this one burst is dropped.
            out.stream = stream;
            out.seq = 0;
            out.privateCall = d.unit;
            out.cc = m_ColourCode;
            return Emit(ts, PACKET_CALL_START, SLOT_HYTERA_SYNC, d.src, d.dst, SyncPayload(d.src, d.dst), true, d.unit,
                        false);
        }
        // deviation from hytera_voice.py: a superframe without embedded LC (its burst B has none; urfd leaves every
        // other superframe so, for MMDVMHost to fill in) gets the voice LC in bursts B..E, so that a radio joining
        // late learns the call. RYSEN passes the burst unchanged, as its Homebrew sources carry MMDVMHost's LC. The
        // choice holds for the whole superframe, so it never mixes two LCs (as ipsc/IpscVoice.cpp)
        std::array<uint8_t, 33> burst = d.payload;
        const uint8_t pos = d.dtypeVseq;
        if (pos == 1)
            out.embVoiceLc = NullEmbeddedLc(burst);
        else if (pos == 0)
            out.embVoiceLc = false;
        if (pos >= 1 && pos <= 4 && out.embVoiceLc)
        {
            const auto frag = EmbeddedLcFragments(VoiceLc(out.privateCall, d.dst, d.src))[pos - 1];
            const auto emb = EmbBytes(out.cc, false, LCSS_B_TO_E[pos - 1]);
            PutBits(burst.data(), EMB_FIRST_BIT, &emb[0], 8);
            PutBits(burst.data(), EMB_LC_BIT, frag.data(), 32);
            PutBits(burst.data(), EMB_LAST_BIT, &emb[1], 8);
        }
        // deviation from hytera_voice.py: the EMB of bursts B..F carries the repeater's colour code, its PI and LCSS
        // kept (RYSEN passes urfd's colour code 1). The AMBE bits and the embedded signalling stay
        else if (pos >= 1)
            RecolourVoiceBurst(burst.data(), out.cc, pos <= 4 ? LCSS_B_TO_E[pos - 1] : LCSS_F);
        return Emit(ts, PACKET_MEDIA, *slotType, d.src, d.dst, *DmrdPayloadToHytera(burst.data(), burst.size(), quality),
                    false, out.privateCall, true);
    }

    if (d.frameType == HBPF_DATA_SYNC && d.dtypeVseq == HBPF_SLT_VTERM)
    {
        if (out.stream != stream)
            return std::nullopt;
        // deviation from hytera_voice.py: the slot type carries the repeater's colour code (RYSEN passes urfd's 1)
        auto burst = d.payload;
        SetBurstSlotType(burst.data(), out.cc, LC_DATA_TYPE_TERMINATOR);
        auto e = Emit(ts, PACKET_TERMINATOR, SLOT_VOICE_LC_TERMINATOR, d.src, d.dst,
                      *DmrdPayloadToHytera(burst.data(), burst.size(), quality), false, out.privateCall, true);
        CloseOut(ts);
        return e;
    }

    // deviation from hytera_voice.py: data DMRDs (CSBK, data header, data blocks) are not encoded; urfd sends none
    return std::nullopt;
}

bool CHyteraVoice::OutStreamOpen(uint8_t ts) const
{
    return (ts == 1 || ts == 2) && m_Out[ts].stream.has_value();
}

std::optional<CHyteraVoice::SEncoded> CHyteraVoice::SynthesizeTerm(uint8_t ts)
{
    // deviation from hytera_voice.py: RYSEN never ends a call that loses its terminator; the session calls this
    // after OUTBOUND_GAP_TIMEOUT_S without a DMRD, so the repeater unkeys. Layout as a real terminator.
    if (!OutStreamOpen(ts))
        return std::nullopt;
    const SOutSlot &out = m_Out[ts];
    const auto lc = VoiceLc(out.privateCall, out.lastDst, out.lastSrc);
    const auto burst = BptcBuildBurst(lc, LC_DATA_TYPE_TERMINATOR, out.cc);
    const auto payload = *DmrdPayloadToHytera(burst.data(), burst.size());
    auto e = Emit(ts, PACKET_TERMINATOR, SLOT_VOICE_LC_TERMINATOR, out.lastSrc, out.lastDst, payload, false,
                  out.privateCall, true);
    CloseOut(ts);
    return e;
}

RPT_NS_END
