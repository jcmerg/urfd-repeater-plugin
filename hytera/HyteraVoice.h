// Hytera IP Multi-Site voice <-> DMRD translation, both directions
//
// Port of RYSEN hytera_voice.py (RYSEN 4af599c, GPLv3),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <random>

#include "core/Dmrd.h"
#include "core/Ns.h"

RPT_NS_BEGIN

// deviation from hytera_voice.py: a wire sequence step (byte 4) of more than this many packets, forward or
// backward, ends the call on that slot; a later voice burst or header opens a new stream
constexpr unsigned INBOUND_SEQ_GAP = 50;

// Hytera's 34-byte, pair-swapped burst -> the 33-byte DMRD burst (hytera_payload_to_dmrd), n == 34
std::optional<std::array<uint8_t, 33>> HyteraPayloadToDmrd(const uint8_t *p, size_t n);
// the 33-byte DMRD burst -> Hytera's form with the quality byte at 32 (dmrd_payload_to_hytera), n == 33
std::optional<std::array<uint8_t, 34>> DmrdPayloadToHytera(const uint8_t *p, size_t n, uint8_t quality = 0);
// one 72-byte media packet to a repeater (_build_outbound)
Bytes BuildHyteraMedia(uint32_t seq, uint8_t ts, uint8_t packetType, uint16_t slotType, uint32_t src, uint32_t dst,
                       const std::array<uint8_t, 34> &payload, bool callStart, bool privateCall, uint8_t cc);
// the quality byte of an uplink media packet (byte 58), 0 when the packet is shorter (hytera_uplink_rssi)
uint8_t HyteraUplinkRssi(const uint8_t *p, size_t n);

// deviation from hytera_voice.py: the colour code a 72-byte media packet of a repeater carries, from the slot type
// of a voice header (1111) or terminator (2222) or from the EMB of a voice burst B..F (8888..CCCC), when that field
// is a codeword without a bit error and not all zero (a zeroed burst is no evidence); nullopt for anything else.
// RYSEN reads no colour code
std::optional<uint8_t> InboundColourCode(const uint8_t *p, size_t n);

// one per repeater session: RYSEN HyteraVoiceTranslator
class CHyteraVoice
{
public:
    using StreamFactory = std::function<uint32_t()>;   // ids must be nonzero; default: random
    explicit CHyteraVoice(uint32_t peerId = 0, StreamFactory f = {});
    void SetPeerId(uint32_t peerId);

    // why Translate gives no DMRD
    enum class EDrop
    {
        NONE,
        BAD_LENGTH,          // not the 72-byte media body
        UNKNOWN_CALL_TYPE,   // neither group nor private
        UNKNOWN_SLOT,        // unknown timeslot marker or slot type
        CONTROL,             // wakeup, Hytera sync
        DATA,                // SMS / data slot types: CHyteraData has the private ones
        DUPLICATE,           // the slot's last wire sequence again
        NO_STREAM,           // terminator without its stream
        NO_STREAM_ID,        // the stream factory gave 0
    };
    struct STranslated
    {
        std::optional<SDmrd> dmrd;
        EDrop drop = EDrop::NONE;   // set when dmrd is empty
    };
    // inbound: one 72-byte media packet -> one DMRD (translate_voice)
    STranslated Translate(const uint8_t *p, size_t n);

    struct SEncoded
    {
        uint8_t ts;
        Bytes packet;   // 72-byte media body
        bool paced;     // false: send at once (header, call start)
    };
    // outbound: one DMRD -> one media packet (encode_voice without late join)
    std::optional<SEncoded> Encode(const SDmrd &d, uint8_t quality = 0);
    bool OutStreamOpen(uint8_t ts) const;
    // the colour code of the outbound streams opened from now on (0..15, 1 by default; others ignored); an open
    // stream keeps the one it began with
    void SetColourCode(uint8_t cc);
    uint8_t ColourCode() const { return m_ColourCode; }
    // the terminator of the open outbound stream on ts, which it closes; nothing without one
    std::optional<SEncoded> SynthesizeTerm(uint8_t ts);

    void Reset();

private:
    struct SCallKey
    {
        uint32_t src = 0, dst = 0;
        uint8_t callType = 0;
        bool operator==(const SCallKey &o) const { return src == o.src && dst == o.dst && callType == o.callType; }
        bool operator!=(const SCallKey &o) const { return !(*this == o); }
    };
    // per slot inbound state, indexed by ts 1 and 2
    struct SInSlot
    {
        std::optional<uint32_t> stream;
        SCallKey call;
        std::optional<uint8_t> lastSeq;
        bool voiceSinceHeader = false;
    };
    // per slot outbound state, indexed by ts 1 and 2
    struct SOutSlot
    {
        std::optional<uint32_t> stream;
        uint32_t seq = 0;
        bool privateCall = false;
        uint32_t lastSrc = 0, lastDst = 0;
        bool embVoiceLc = false;   // this superframe's bursts B..E carry the voice LC (the DMRD's had none)
        uint8_t cc = 1;            // the colour code of the stream, pinned when it opens
    };

    std::optional<uint32_t> NewStreamId();
    SEncoded Emit(uint8_t ts, uint8_t packetType, uint16_t slotType, uint32_t src, uint32_t dst,
                  const std::array<uint8_t, 34> &payload, bool callStart, bool privateCall, bool paced);
    void CloseOut(uint8_t ts);

    uint32_t m_PeerId;
    uint8_t m_ColourCode = 1;
    StreamFactory m_StreamFactory;
    std::mt19937 m_Rng;
    std::array<SInSlot, 3> m_In{};
    uint8_t m_DmrdSeq = 0;
    std::array<SOutSlot, 3> m_Out{};
};

RPT_NS_END
