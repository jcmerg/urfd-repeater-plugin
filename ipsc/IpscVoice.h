// IPSC GROUP_VOICE / PRIVATE_VOICE <-> DMRD translation and the paced 60 ms outbound delivery
//
// Port of RYSEN ipsc_voice.py (RYSEN 4af599c, GPLv3), inbound path ported there from ipsc2hbp (b85edda),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
// The inbound call boundary and late entry follow ipsc2hbp translate/translator.py (ipsc2hbp b85edda, GPLv3),
// Copyright (C) 2026 Cortney T. Buffington, N0MJS
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <random>

#include "core/Dmrd.h"
#include "core/Ns.h"

RPT_NS_BEGIN

// _paced_next_deadline: the next slot is previous + 60 ms, or now + 60 ms when previous lies in the past;
// overdue slots are never fired back to back
Clock PacedNextDeadline(Clock previous, Clock now);

// deviation from ipsc_voice.py and ipsc2hbp translator.py: the colour code an IPSC voice packet of a repeater
// carries, if its field is clean, else nothing. IPSC carries the fields the repeater decoded, without their FEC:
// the slot type of VOICE_HEAD / VOICE_TERM (colour code << 4 | data type) after the LC's RS(12,9) parity, and the
// EMB of bursts B..F (colour code << 4 | PI << 3 | LCSS << 1) as their last byte. Clean is: a header or terminator
// of the extended layout whose data type is its own and whose LC passes its RS(12,9) check; a burst at a known
// superframe position pos (1..5 for B..F) whose EMB byte has PI 0, the LCSS of that position, a clear low bit,
// and is not zero. The RS(12,9) check covers the LC only, not the slot type byte [51]: that byte is taken because a
// header whose LC arrived intact was received well, and the repeater decoded the slot type's Golay(20,8) before
// it. Neither RYSEN nor ipsc2hbp reads a colour code
std::optional<uint8_t> IpscInboundColourCode(const uint8_t *p, size_t n, uint8_t burstType, int pos);

// the IPSC EMB byte of burst pos 1..5 (B..F) on colour code cc, PI 0: the first byte of the QR(16,7) EMB without
// its parity bit
uint8_t IpscEmbByte(uint8_t cc, int pos);

// one per repeater session: RYSEN IpscVoiceTranslator
class CIpscVoice
{
public:
    explicit CIpscVoice(uint32_t masterId, bool tsPreferCallInfo = false);

    // unsigned IPSC packets; the session signs and sends them
    using SendFn = std::function<void(const Bytes &ipscPacket)>;
    void SetSend(SendFn fn);                                        // set_send_callback
    // _send_alias: false when the repeater's OPTIONS say ALIAS=0; then the voice LC goes out
    // in the embedded signalling instead of what the DMRD carries
    void SetSendAlias(bool on);
    // deviation from ipsc_voice.py: the colour code of the outbound streams opened from now on (0..15, 1 by
    // default; others ignored); an open stream keeps the one it opened with. RYSEN sends colour code 1
    void SetColourCode(uint8_t cc);
    uint8_t ColourCode() const { return m_ColourCode; }
    void LearnPeerHeader(const uint8_t *p, size_t n, bool privateCall);   // learn_peer_header

    // inbound: GROUP_VOICE/PRIVATE_VOICE packet (auth already stripped) -> DMRD, or nothing.
    // peerId is the packet's IPSC peer ID (bytes 1..4) as the session checked it. colourCode, when given, gets
    // the colour code of a clean field of the packet (IpscInboundColourCode at the burst's position), else nothing
    std::optional<SDmrd> Translate(const uint8_t *p, size_t n, uint8_t ts, uint8_t burstType, bool privateCall,
                                   uint32_t peerId, std::optional<uint8_t> *colourCode = nullptr);

    // outbound: urfd DMRD -> IPSC packets through SendFn; HEAD/TERM at once, voice paced at 60 ms
    void HandleOutbound(const SDmrd &d, Clock now);
    // encode: the synchronous single packet build of RYSEN's unit tests
    std::optional<Bytes> Encode(const SDmrd &d);

    void Poll(Clock now);            // fires due 60 ms slots; replaces Twisted callLater
    Clock NextDeadline() const;      // earliest due slot, +inf when idle
    void Reset();

private:
    friend struct CIpscVoiceProbe;   // white-box tests

    using Lc = std::array<uint8_t, 9>;
    using EmbLc = std::array<std::array<uint8_t, 4>, 4>;   // fragments of bursts B..E
    using Frag = std::array<uint8_t, 4>;

    // where the embedded LC fragments of the current superframe come from
    enum { EMB_UNDECIDED = 0, EMB_FROM_PEER = 1, EMB_VOICE_LC = 2 };

    struct SQueued
    {
        uint8_t pos = 0;
        std::array<uint8_t, 19> ambe{};
        Frag emb{};   // the DMRD's embedded LC fragment, zero when it has none
    };
    struct SPendingTerm
    {
        Lc lc{};
        uint32_t src = 0, dst = 0;
    };

    void InitOutboundDeliveryState();
    void ClearTs(int ts);
    Bytes BuildVoice(uint8_t opcode, uint32_t src, uint32_t dst, uint8_t callInfo, const std::array<uint8_t, 12> &rtp,
                     const Bytes &payload, uint8_t callSeq, bool privateCall) const;
    uint8_t OutboundOpcode(int ts) const;
    std::array<uint8_t, 12> NextRtpHdr(int ts, uint8_t pt, bool advanceTs = false);
    void CancelDeliveryTimer(int ts);
    void ArmDeliveryTimer(int ts, Clock now);
    void DeliverSlot(int ts, Clock now);
    Bytes BuildTermPacket(int ts, const Lc &lc, uint32_t src, uint32_t dst);
    void SendPendingTerm(int ts);
    void CloseReplacedStream(int ts);
    void TrimDeliveryBacklog(int ts);
    void SynthesizeStreamTerm(int ts);
    void ClearDeliveryTs(int ts);
    Frag TxEmb(int &embSrc, const std::optional<EmbLc> &voiceEmb, int pos, const Frag &dmrdFrag) const;
    void Send(const Bytes &pkt) const;

    // per slot arrays are indexed by ts 1 and 2
    uint32_t m_MasterId;
    uint8_t m_PeerCallType;
    uint8_t m_PeerPrivateCallType;
    std::array<uint8_t, 4> m_PeerCallCtrl;
    bool m_TsPreferCallInfo;
    SendFn m_Send;
    bool m_SendAlias = true;
    uint8_t m_ColourCode = 1;

    // inbound (RYSEN _out_*: out towards the router)
    std::array<std::optional<uint32_t>, 3> m_OutStreamId;
    std::array<uint8_t, 3> m_OutIpscStreamId{};
    std::array<uint32_t, 3> m_OutIpscPeerId{};
    uint8_t m_OutSeq = 0;
    std::array<int, 3> m_OutFramePos{};
    std::array<std::optional<Lc>, 3> m_OutLc;
    std::array<std::optional<EmbLc>, 3> m_OutEmbLc;
    std::array<std::optional<uint32_t>, 3> m_OutLastRtpTs;   // ipsc2hbp _out_last_rtp_ts
    std::array<int, 3> m_OutEmbSrc{};

    // outbound delivery (RYSEN _del_*)
    std::array<std::optional<Lc>, 3> m_DelLc;
    std::array<std::optional<EmbLc>, 3> m_DelEmbLc;
    std::array<uint8_t, 3> m_DelStreamId{};
    std::array<std::optional<uint32_t>, 3> m_DelHbpStream;
    std::array<std::deque<SQueued>, 3> m_DelBuf;
    std::array<int, 3> m_DelBurstPos{};
    std::array<std::optional<Clock>, 3> m_DelTimer;   // due time of the armed slot timer
    std::array<Clock, 3> m_DelNextSlot{};
    std::array<int, 3> m_DelConsecSynth{};
    std::array<std::optional<Clock>, 3> m_DelWaitFrom;   // since when an empty slot waits for its burst
    std::array<int, 3> m_DelPosOffset{};                 // wire superframe position minus the DMRD's
    std::array<Clock, 3> m_DelLastArrival{};             // when the last voice burst came from urfd
    int LateBy(int ts) const;
    std::array<std::optional<SPendingTerm>, 3> m_DelPendingTerm;
    std::array<uint16_t, 3> m_DelRtpSeq{};
    std::array<uint32_t, 3> m_DelRtpTs{};
    std::array<bool, 3> m_DelPrivate{};
    std::array<int, 3> m_DelEmbSrc{};
    std::array<std::optional<uint8_t>, 3> m_DelCc;       // the colour code of the stream, pinned when it opens
    uint8_t m_DelStreamCtr = 0;

    std::mt19937 m_Rng;
};

RPT_NS_END
