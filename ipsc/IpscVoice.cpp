// IPSC GROUP_VOICE / PRIVATE_VOICE <-> DMRD translation and the paced 60 ms outbound delivery
//
// Port of RYSEN ipsc_voice.py (RYSEN 4af599c, GPLv3), inbound path ported there from ipsc2hbp (b85edda),
// Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>
// The inbound call boundary and late entry follow ipsc2hbp translate/translator.py (ipsc2hbp b85edda, GPLv3),
// Copyright (C) 2026 Cortney T. Buffington, N0MJS
//
// deviation from ipsc_voice.py: the talker alias embedding (_ta_emb, _bind_ta, talker_alias.py) is left out.
// urfd's core puts its talker alias into the DMRD embedded LC, and the translator carries the embedded
// signalling it finds in the DMRD unchanged; inbound it keeps the repeater's embedded LC fragments.
//
// deviation from ipsc_voice.py and ipsc2hbp translator.py: both send colour code 1 in everything they build for a
// repeater and read none. Here the slot type of VOICE_HEAD / VOICE_TERM and the EMB byte of bursts B..F go out on
// the colour code of the session (SetColourCode), pinned per outbound stream, and Translate reports the colour code
// of a clean inbound field (IpscInboundColourCode). The DMRD towards urfd is built on colour code 1 as before.
//
// deviation from ipsc_voice.py: the Twisted reactor.callLater timers become a due time per slot that
// Poll(now) fires and NextDeadline() reports; reactor.seconds() becomes the now argument.
#include "ipsc/IpscVoice.h"

#include <algorithm>
#include <limits>

#include "core/AmbeConv.h"
#include "core/Bptc.h"
#include "core/ColourCode.h"
#include "ipsc/IpscConst.h"

RPT_NS_BEGIN

namespace
{

using Lc = std::array<uint8_t, 9>;
using Frag = std::array<uint8_t, 4>;

// RYSEN const.py
const std::array<uint8_t, 3> LC_OPT = {0x00, 0x00, 0x20};
// ipsc2hbp translator.py, ipsc/const.py
const std::array<uint8_t, 3> LC_OPT_PVT = {0x03, 0x00, 0x00};
constexpr uint8_t FLCO_GROUP = 0x00;
constexpr uint8_t FLCO_PRIVATE = 0x03;
constexpr uint8_t LC_SO_PRIVACY = 0x40;     // service options of a voice LC (ETSI TS 102 361-2, 7.2.1)
constexpr size_t GV_CTRL_OFF = 32;          // voice burst control byte
constexpr uint8_t GV_CTRL_LC_ERR = 0x80;    // embedded LC failed its check
constexpr uint8_t GV_CTRL_SYNC = 0x40;      // burst A
constexpr uint8_t GV_CTRL_EMB_LC = 0x10;    // reassembled embedded LC present (burst E)
constexpr size_t GV_BE_LC_FLCO_OFF = 56;    // FLCO of the LC repeat on burst E
constexpr uint32_t OUT_RTP_MAX_FWD = 8000;  // largest forward RTP timestamp jump (8 kHz) within one call
constexpr uint8_t HBPF_SLT_VHEAD = 0x1;
constexpr uint8_t HBPF_SLT_VTERM = 0x2;
// SDmrd.frameType (DMRD byte 15 bits 4..5): HBPF_VOICE, HBPF_VOICE_SYNC, HBPF_DATA_SYNC
constexpr uint8_t HBPF_VOICE = 0x0;
constexpr uint8_t HBPF_VOICE_SYNC = 0x1;
constexpr uint8_t HBPF_DATA_SYNC = 0x2;

// dmr_utils3 const.py: BS_VOICE_SYNC and EMB of bursts B..F (colour code 1, PI 0)
const uint8_t BS_VOICE_SYNC[6] = {0x75, 0x5F, 0xD7, 0xDF, 0x75, 0xF7};
constexpr uint8_t EMB_COLOUR_CODE = 1;
const uint8_t EMB_LCSS[5] = {1, 3, 3, 2, 0};   // B first, C and D continuation, E last, F single
// the EMB of burst pos 1..5 (B..F): {0x13, 0x91}, {0x17, 0x74}, {0x17, 0x74}, {0x15, 0x07}, {0x11, 0xE2}
std::array<uint8_t, 2> Emb(int pos, bool pi) { return EmbBytes(EMB_COLOUR_CODE, pi, EMB_LCSS[pos - 1]); }
constexpr uint8_t MAX_COLOUR_CODE = 15;

constexpr size_t MAX_DELIVERY_BACKLOG = 12;   // two DMR superframes / 720 ms
constexpr double LATE_BURST_POLL_S = 0.005;   // how often an empty slot looks for its late burst

uint32_t Get24(const uint8_t *p) { return (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2]; }
uint32_t Get32(const uint8_t *p) { return (uint32_t(p[0]) << 24) | Get24(p + 1); }
void Push24(Bytes &b, uint32_t v) { b.push_back(uint8_t(v >> 16)); b.push_back(uint8_t(v >> 8)); b.push_back(uint8_t(v)); }
void Push32(Bytes &b, uint32_t v) { b.push_back(uint8_t(v >> 24)); Push24(b, v); }

bool GetBit(const uint8_t *p, int i) { return (p[i / 8] >> (7 - i % 8)) & 1; }
void SetBit(uint8_t *p, int i, bool v)
{
    const uint8_t m = uint8_t(0x80 >> (i % 8));
    if (v)
        p[i / 8] |= m;
    else
        p[i / 8] &= uint8_t(~m);
}
// nbits bits from src (MSB first) into dst at bit offset at
void PutBits(uint8_t *dst, int at, const uint8_t *src, int nbits)
{
    for (int i = 0; i < nbits; i++)
        SetBit(dst, at + i, GetBit(src, i));
}

bool IsNull(const Frag &f) { return f == Frag{}; }

// LC_OPT + dst + src
// deviation from ipsc_voice.py: a private call takes the FLCO of a unit to unit voice LC (0x03), so that the
// LC matches the DMRD unit flag (as ipsc2hbp translator.py _LC_OPT_PVT)
Lc VoiceLc(uint32_t dst, uint32_t src, bool privateCall)
{
    Lc lc{};
    const auto &opt = privateCall ? LC_OPT_PVT : LC_OPT;
    std::copy(opt.begin(), opt.end(), lc.begin());
    lc[3] = uint8_t(dst >> 16); lc[4] = uint8_t(dst >> 8); lc[5] = uint8_t(dst);
    lc[6] = uint8_t(src >> 16); lc[7] = uint8_t(src >> 8); lc[8] = uint8_t(src);
    return lc;
}

// _decode_lc_from_dmrd
// deviation from ipsc_voice.py: BptcDecodeLc checks the RS(12,9) parity; a header that fails it falls back to
// LC_OPT + dst + src, the LC RYSEN builds when it has none, instead of passing on damaged LC bits
Lc DecodeLcFromDmrd(const SDmrd &d)
{
    Lc lc;
    if (BptcDecodeLc(d.payload.data(), lc))
        return lc;
    return VoiceLc(d.dst, d.src, d.unit);
}

// the 32 LC bits of the embedded signalling of a DMRD voice burst (bits 116..147)
Frag DmrdEmbFragment(const std::array<uint8_t, 33> &payload)
{
    Frag f{};
    for (int i = 0; i < 32; i++)
        SetBit(f.data(), i, GetBit(payload.data(), 116 + i));
    return f;
}

// _build_embed: the 48 bits between the AMBE halves of a voice burst
void BuildEmbed(uint8_t *payload33, int pos, const Frag &lcBits, bool pi)
{
    if (pos == 0)
    {
        PutBits(payload33, 108, BS_VOICE_SYNC, 48);
        return;
    }
    const auto emb = Emb(pos, pi);
    PutBits(payload33, 108, &emb[0], 8);
    PutBits(payload33, 116, lcBits.data(), 32);
    PutBits(payload33, 148, &emb[1], 8);
}

// _build_ipsc_voice_payload: Motorola LC payload of VOICE_HEAD / VOICE_TERM (23 bytes after the burst type)
// deviation from ipsc_voice.py: the slot type byte after the RS parity is on colour code cc (RYSEN: 0x11 / 0x12)
void AppendIpscVoicePayload(Bytes &b, const Lc &lc, uint8_t burstType, uint8_t cc)
{
    const bool head = burstType == VOICE_HEAD;
    const auto fec = Rs129Parity(lc, head ? 1 : 2);
    const uint8_t fixed[] = {0x80, 0x00, 0x0A, 0x80, 0x0A, 0x00, 0x60};
    b.insert(b.end(), fixed, fixed + sizeof fixed);
    b.insert(b.end(), lc.begin(), lc.end());
    b.insert(b.end(), fec.begin(), fec.end());
    const uint8_t tail[] = {0x00, uint8_t(cc << 4 | (head ? HBPF_SLT_VHEAD : HBPF_SLT_VTERM)), 0x00, 0x00};
    b.insert(b.end(), tail, tail + sizeof tail);
}

// _build_slot_voice_payload: Motorola SLOT_VOICE payload (bytes 30.. of the packet)
// deviation from ipsc_voice.py: the EMB byte of bursts B..F is on colour code cc (RYSEN: colour code 1)
Bytes BuildSlotVoicePayload(int ts, int pos, const std::array<uint8_t, 19> &ambe, const Frag &emb, const Lc &lc,
                            uint8_t cc)
{
    Bytes b;
    b.push_back(ts == 2 ? SLOT2_VOICE : SLOT1_VOICE);
    if (pos == 0)
    {
        b.push_back(0x14);
        b.push_back(0x40);
        b.insert(b.end(), ambe.begin(), ambe.end());
        return b;
    }
    if (pos == 4)
    {
        b.push_back(0x22);
        b.push_back(0x16);
        b.insert(b.end(), ambe.begin(), ambe.end());
        b.insert(b.end(), emb.begin(), emb.end());
        b.insert(b.end(), lc.begin(), lc.end());
        b.push_back(IpscEmbByte(cc, pos));
        return b;
    }
    b.push_back(0x19);
    b.push_back(0x06);
    b.insert(b.end(), ambe.begin(), ambe.end());
    if (pos == 5)
    {
        const uint8_t tail[] = {0x00, 0x00, 0x00, 0x00, IpscEmbByte(cc, pos)};
        b.insert(b.end(), tail, tail + sizeof tail);
        return b;
    }
    b.insert(b.end(), emb.begin(), emb.end());
    b.push_back(IpscEmbByte(cc, pos));
    return b;
}

// _extract_ambe_from_dmrd: DMRD 33 byte voice payload -> 19 byte IPSC AMBE block
std::array<uint8_t, 19> ExtractAmbeFromDmrd(const std::array<uint8_t, 33> &payload)
{
    std::array<std::array<uint8_t, 9>, 3> a72;
    ExtractAmbe72(payload.data(), a72);
    std::array<uint8_t, 19> out{};
    JoinIpscAmbe({Ambe72To49(a72[0]), Ambe72To49(a72[1]), Ambe72To49(a72[2])}, out.data());
    return out;
}

// _make_ambe_silence_ipsc
std::array<uint8_t, 19> MakeAmbeSilenceIpsc()
{
    const std::array<uint8_t, 9> s72 = {0xAC, 0xAA, 0x40, 0x20, 0x00, 0x44, 0x40, 0x80, 0x80};
    const auto s49 = Ambe72To49(s72);
    std::array<uint8_t, 19> out{};
    JoinIpscAmbe({s49, s49, s49}, out.data());
    return out;
}

const std::array<uint8_t, 19> &AmbeSilenceIpsc()
{
    static const std::array<uint8_t, 19> s = MakeAmbeSilenceIpsc();
    return s;
}

// _dmrd_voice_position: superframe position from the DMRD flags
int DmrdVoicePosition(uint8_t frameType, uint8_t dtype)
{
    if (frameType == HBPF_VOICE_SYNC)
        return 0;
    if (dtype == 4)
        return 4;
    if (dtype >= 5)
        return 5;
    return std::max<int>(dtype, 1);
}

}   // namespace

uint8_t IpscEmbByte(uint8_t cc, int pos)
{
    return uint8_t(EmbBytes(cc, false, EMB_LCSS[pos - 1])[0] & 0xFE);
}

std::optional<uint8_t> IpscInboundColourCode(const uint8_t *p, size_t n, uint8_t burstType, int pos)
{
    if (burstType == VOICE_HEAD || burstType == VOICE_TERM)
    {
        if (n < GV_HEAD_LEN)
            return std::nullopt;
        const uint8_t dataType = burstType == VOICE_HEAD ? HBPF_SLT_VHEAD : HBPF_SLT_VTERM;
        const uint8_t slotType = p[GV_HEAD_SLOT_TYPE_OFF];
        if ((slotType & 0x0F) != dataType)
            return std::nullopt;
        Lc lc;
        std::copy(p + GV_HEAD_LC_OFF, p + GV_HEAD_LC_OFF + lc.size(), lc.begin());
        const auto fec = Rs129Parity(lc, dataType);
        if (!std::equal(fec.begin(), fec.end(), p + GV_HEAD_RS_OFF))
            return std::nullopt;
        return uint8_t(slotType >> 4);
    }
    if (pos < 1 || pos > 5 || n <= GV_VOICE_COUNT_OFF)
        return std::nullopt;
    const uint8_t count = p[GV_VOICE_COUNT_OFF];
    if (count != GV_VOICE_COUNT_BCDF && count != GV_VOICE_COUNT_E)
        return std::nullopt;
    const size_t at = GV_VOICE_COUNT_OFF + count;
    if (at >= n)
        return std::nullopt;
    // PI 0, the LCSS of the position and a clear low bit at once; zero (colour code 0 in burst F) teaches nothing
    const uint8_t emb = p[at];
    if (emb == 0 || emb != IpscEmbByte(uint8_t(emb >> 4), pos))
        return std::nullopt;
    return uint8_t(emb >> 4);
}

// deviation from ipsc_voice.py: a slot sent late by less than a slot keeps the cadence, the next one is due
// 60 ms after the due time of this one. RYSEN counts 60 ms from every late callback, so the lateness of each
// one (the reactor's, here the protocol thread's wake-up, a millisecond or two) adds up: the wire ran at some
// 62 ms a burst, slower than a real-time source, and a long call lost whole superframes to the delivery
// backlog bound. After a stall of a slot or more it still counts from now, never sending overdue slots back
// to back. The price: a slot late by L (0 < L < 60 ms) is followed by the next one after 60 ms - L, so from
// 30 ms of lateness on that burst moves up by more than half a slot, down to 1 ms after it at 59 ms; RYSEN's
// rule avoids that compression on purpose. It is acceptable: the wake-up lateness is normally 1-2 ms (the
// task loop waits at least 1 ms), a stall of tens of ms is rare, and a repeater takes one early burst as
// jitter, while the drift of RYSEN's rule cost whole superframes in every long call.
Clock PacedNextDeadline(Clock previous, Clock now)
{
    if (now >= previous + SLOT_INTERVAL_S)
        return now + SLOT_INTERVAL_S;
    return previous + SLOT_INTERVAL_S;
}

CIpscVoice::CIpscVoice(uint32_t masterId, bool tsPreferCallInfo)
    : m_MasterId(masterId),
      m_PeerCallType(DEFAULT_PEER_CALL_TYPE),
      m_PeerPrivateCallType(DEFAULT_PRIVATE_PEER_CALL_TYPE),
      m_PeerCallCtrl(DEFAULT_PEER_CALL_CTRL),
      m_TsPreferCallInfo(tsPreferCallInfo),
      m_Rng(std::random_device{}())
{
    InitOutboundDeliveryState();
}

void CIpscVoice::InitOutboundDeliveryState()
{
    for (int ts = 1; ts <= 2; ts++)
    {
        m_DelLc[ts].reset();
        m_DelEmbLc[ts].reset();
        m_DelStreamId[ts] = 0;
        m_DelHbpStream[ts].reset();
        // ordered queues keep superframe generations apart; a map keyed by position 0..5 overwrote them
        m_DelBuf[ts].clear();
        m_DelBurstPos[ts] = 0;
        m_DelTimer[ts].reset();
        m_DelNextSlot[ts] = 0.0;
        m_DelConsecSynth[ts] = 0;
        m_DelWaitFrom[ts].reset();
        m_DelPosOffset[ts] = 0;
        m_DelPendingTerm[ts].reset();
        m_DelRtpSeq[ts] = 0;
        m_DelRtpTs[ts] = 0;
        m_DelPrivate[ts] = false;
        m_DelEmbSrc[ts] = EMB_UNDECIDED;
        m_DelCc[ts].reset();
    }
    m_DelStreamCtr = 0;
}

void CIpscVoice::SetSend(SendFn fn) { m_Send = std::move(fn); }

void CIpscVoice::SetSendAlias(bool on) { m_SendAlias = on; }

void CIpscVoice::SetColourCode(uint8_t cc)
{
    if (cc <= MAX_COLOUR_CODE)
        m_ColourCode = cc;
}

void CIpscVoice::LearnPeerHeader(const uint8_t *p, size_t n, bool privateCall)
{
    if (n < 17)
        return;
    if (privateCall)
        m_PeerPrivateCallType = p[12];
    else
        m_PeerCallType = p[12];
    std::copy(p + 13, p + 17, m_PeerCallCtrl.begin());
}

void CIpscVoice::Reset()
{
    for (int ts = 1; ts <= 2; ts++)
        CancelDeliveryTimer(ts);
    for (int ts = 1; ts <= 2; ts++)
    {
        m_OutStreamId[ts].reset();
        m_OutIpscStreamId[ts] = 0;
        m_OutIpscPeerId[ts] = 0;
        m_OutLc[ts].reset();
        m_OutEmbLc[ts].reset();
        m_OutFramePos[ts] = 0;
        m_OutEmbSrc[ts] = EMB_UNDECIDED;
        m_OutLastRtpTs[ts].reset();
    }
    m_OutSeq = 0;
    InitOutboundDeliveryState();
}

std::optional<SDmrd> CIpscVoice::Translate(const uint8_t *p, size_t n, uint8_t ts, uint8_t burstType, bool privateCall,
                                           uint32_t peerId, std::optional<uint8_t> *colourCode)
{
    if (colourCode)
        colourCode->reset();
    // ipsc_master.py _on_ipsc_voice drops shorter packets before translate; here the translator checks itself
    if (n < GV_MIN_LEN || (ts != 1 && ts != 2))
        return std::nullopt;

    if (burstType != VOICE_HEAD && burstType != VOICE_TERM)
    {
        const uint8_t tsCi = (p[GV_CALL_INFO_OFF] & TS_CALL_MSK) ? 2 : 1;
        if (m_TsPreferCallInfo && tsCi != ts)
            ts = tsCi;
    }

    // deviation from ipsc_voice.py: an encrypted private call (the privacy bit of the call info) keeps the mark in
    // the DMRD, the service options of the header's LC and the PI bit of the EMB; urfd refuses the call by it
    const bool encrypted = privateCall && (p[GV_CALL_INFO_OFF] & PRIVACY_MSK);
    const uint8_t ipscStreamId = p[GV_CALL_SEQ_OFF];
    const uint32_t src = Get24(p + GV_SRC_SUB_OFF);
    const uint32_t dst = Get24(p + GV_DST_GROUP_OFF);

    // deviation from ipsc_voice.py: the call boundary follows the RTP timestamp, not the IPSC call seq
    // (as ipsc2hbp translator.py). XPR8400 firmware changes the call seq every superframe when it interleaves
    // a talker alias; a new call restarts the 8 kHz RTP timestamp, which shows as a jump.
    const std::optional<uint32_t> prevRtp = m_OutLastRtpTs[ts];
    std::optional<uint32_t> rtpNow;
    if (n >= 26)
    {
        rtpNow = Get32(p + 22);
        m_OutLastRtpTs[ts] = rtpNow;
    }
    const bool rtpContinues = !prevRtp || !rtpNow || uint32_t(*rtpNow - *prevRtp) <= OUT_RTP_MAX_FWD;
    const bool otherPeer = m_OutIpscPeerId[ts] != peerId;

    auto newStream = [&] {
        m_OutStreamId[ts] = uint32_t(m_Rng());   // os.urandom(4)
        m_OutIpscStreamId[ts] = ipscStreamId;
        m_OutIpscPeerId[ts] = peerId;
        m_OutEmbSrc[ts] = EMB_UNDECIDED;
    };

    SDmrd d;
    d.slot = ts;

    if (burstType == VOICE_HEAD)
    {
        // deviation from ipsc_voice.py and from ipsc2hbp translator.py: besides another call seq (or peer), an RTP
        // discontinuity at a HEAD also starts a new stream, for a new call that came without a TERM in between
        if (m_OutStreamId[ts] && (m_OutIpscStreamId[ts] != ipscStreamId || otherPeer || !rtpContinues))
            ClearTs(ts);
        if (!m_OutStreamId[ts])
            newStream();
        m_OutFramePos[ts] = 0;
        m_OutEmbSrc[ts] = EMB_UNDECIDED;
        const Lc lc = VoiceLc(dst, src, privateCall);
        m_OutLc[ts] = lc;
        m_OutEmbLc[ts] = EmbeddedLcFragments(lc);
        Lc air = lc;
        if (encrypted)
            air[2] |= LC_SO_PRIVACY;
        d.payload = BptcBuildBurst(air, 1);
        d.frameType = HBPF_DATA_SYNC;
        d.dtypeVseq = HBPF_SLT_VHEAD;
    }
    else if (burstType == VOICE_TERM)
    {
        // deviation from ipsc_voice.py: a TERM needs only an active stream of the same peer, its call seq is not
        // compared (as ipsc2hbp translator.py)
        if (!m_OutStreamId[ts] || otherPeer)
            return std::nullopt;
        const Lc lc = m_OutLc[ts] ? *m_OutLc[ts] : VoiceLc(dst, src, privateCall);
        d.payload = BptcBuildBurst(lc, 2);
        d.frameType = HBPF_DATA_SYNC;
        d.dtypeVseq = HBPF_SLT_VTERM;
    }
    else
    {
        // deviation from ipsc_voice.py: a voice burst ends the stream on an RTP jump or another peer, not on
        // another call seq (as ipsc2hbp translator.py)
        if (m_OutStreamId[ts] && (otherPeer || !rtpContinues))
            ClearTs(ts);
        if (!m_OutStreamId[ts])
        {
            // deviation from ipsc_voice.py: late entry anchors only on a burst E that carries the voice LC
            // (as ipsc2hbp translator.py): the embedded LC flag set, the LC error flag clear and the FLCO of the
            // LC repeat that of a group (or private) voice LC; a talker alias or GPS LC in burst E puts alias
            // bytes into the header src/dst. RYSEN requires the control byte to be exactly 0x16.
            if (n <= GV_BE_LC_FLCO_OFF)
                return std::nullopt;
            const uint8_t ctrl = p[GV_CTRL_OFF];
            if (!(ctrl & GV_CTRL_EMB_LC) || (ctrl & GV_CTRL_LC_ERR))
                return std::nullopt;
            if (p[GV_BE_LC_FLCO_OFF] != (privateCall ? FLCO_PRIVATE : FLCO_GROUP))
                return std::nullopt;
            const Lc lc = VoiceLc(dst, src, privateCall);
            newStream();
            m_OutLc[ts] = lc;
            m_OutEmbLc[ts] = EmbeddedLcFragments(lc);
            m_OutFramePos[ts] = 4;
        }
        if (n < GV_VOICE_LEN)
            return std::nullopt;
        std::array<std::array<uint8_t, 7>, 3> a49;
        SplitIpscAmbe(p + 33, a49);
        InsertAmbe72(d.payload.data(), {Ambe49To72(a49[0]), Ambe49To72(a49[1]), Ambe49To72(a49[2])});
        // deviation from ipsc_voice.py: burst A re-syncs the superframe (as ipsc2hbp translator.py), so that
        // after a lost burst a fragment never gets another burst's EMB
        if (p[GV_CTRL_OFF] & GV_CTRL_SYNC)
            m_OutFramePos[ts] = 0;
        const int pos = m_OutFramePos[ts] % 6;
        Frag lcBits{};
        if (pos == 0)
            m_OutEmbSrc[ts] = EMB_UNDECIDED;
        else if (pos <= 4)
        {
            // deviation from ipsc_voice.py: the repeater's embedded LC fragments (bytes 52..55 of bursts B..E)
            // go into the DMRD unchanged, so that a radio's GPS Info LC or talker alias reaches urfd. RYSEN
            // rebuilds them from the voice LC; that is done here only for a superframe whose first fragment
            // from the repeater is null, and then for all its fragments, so a superframe never mixes two LCs
            Frag rpt{};
            if (n >= 56)
                std::copy(p + 52, p + 56, rpt.begin());
            if (m_OutEmbSrc[ts] == EMB_UNDECIDED)
                m_OutEmbSrc[ts] = IsNull(rpt) ? EMB_VOICE_LC : EMB_FROM_PEER;
            if (m_OutEmbSrc[ts] == EMB_FROM_PEER)
                lcBits = rpt;
            else if (m_OutEmbLc[ts])
                lcBits = (*m_OutEmbLc[ts])[pos - 1];
        }
        BuildEmbed(d.payload.data(), pos, lcBits, encrypted);
        if (colourCode)
            *colourCode = IpscInboundColourCode(p, n, burstType, pos);
        d.frameType = pos == 0 ? HBPF_VOICE_SYNC : HBPF_VOICE;
        d.dtypeVseq = uint8_t(pos);
        m_OutFramePos[ts]++;
    }

    // deviation from ipsc_voice.py: src/dst come from the call's locked LC, not from the packet header, which
    // carries alias bytes on a talker alias superframe (as ipsc2hbp translator.py)
    const Lc locked = m_OutLc[ts] ? *m_OutLc[ts] : VoiceLc(dst, src, privateCall);
    d.unit = privateCall;
    d.seq = m_OutSeq;
    d.src = Get24(&locked[6]);
    d.dst = Get24(&locked[3]);
    d.rptr = peerId;
    d.streamId = *m_OutStreamId[ts];
    d.ber = 0;
    d.rssi = 0;
    m_OutSeq = uint8_t(m_OutSeq + 1);

    if (colourCode && (burstType == VOICE_HEAD || burstType == VOICE_TERM))
        *colourCode = IpscInboundColourCode(p, n, burstType, 0);
    if (burstType == VOICE_TERM)
        ClearTs(ts);
    return d;
}

void CIpscVoice::ClearTs(int ts)
{
    m_OutStreamId[ts].reset();
    m_OutIpscStreamId[ts] = 0;
    m_OutIpscPeerId[ts] = 0;
    m_OutLc[ts].reset();
    m_OutEmbLc[ts].reset();
    m_OutFramePos[ts] = 0;
    m_OutEmbSrc[ts] = EMB_UNDECIDED;
}

Bytes CIpscVoice::BuildVoice(uint8_t opcode, uint32_t src, uint32_t dst, uint8_t callInfo,
                             const std::array<uint8_t, 12> &rtp, const Bytes &payload, uint8_t callSeq,
                             bool privateCall) const
{
    Bytes b;
    b.reserve(30 + payload.size());
    b.push_back(opcode);
    Push32(b, m_MasterId);
    b.push_back(callSeq);
    Push24(b, src);
    Push24(b, dst);
    b.push_back(privateCall ? m_PeerPrivateCallType : m_PeerCallType);
    b.insert(b.end(), m_PeerCallCtrl.begin(), m_PeerCallCtrl.end());
    b.push_back(callInfo);
    b.insert(b.end(), rtp.begin(), rtp.end());
    b.insert(b.end(), payload.begin(), payload.end());
    return b;
}

uint8_t CIpscVoice::OutboundOpcode(int ts) const { return m_DelPrivate[ts] ? PRIVATE_VOICE : GROUP_VOICE; }

std::array<uint8_t, 12> CIpscVoice::NextRtpHdr(int ts, uint8_t pt, bool advanceTs)
{
    const uint16_t seq = m_DelRtpSeq[ts];
    const uint32_t tsv = m_DelRtpTs[ts];
    const std::array<uint8_t, 12> hdr = {0x80, pt, uint8_t(seq >> 8), uint8_t(seq),
                                         uint8_t(tsv >> 24), uint8_t(tsv >> 16), uint8_t(tsv >> 8), uint8_t(tsv),
                                         0, 0, 0, 0};
    m_DelRtpSeq[ts] = uint16_t(seq + 1);
    if (advanceTs)
        m_DelRtpTs[ts] = tsv + 480;
    return hdr;
}

void CIpscVoice::CancelDeliveryTimer(int ts) { m_DelTimer[ts].reset(); }

void CIpscVoice::ArmDeliveryTimer(int ts, Clock now)
{
    // callLater(max(0, next_slot - now)) fires at max(next_slot, now)
    m_DelTimer[ts] = std::max(m_DelNextSlot[ts], now);
}

void CIpscVoice::Poll(Clock now)
{
    for (int ts = 1; ts <= 2; ts++)
    {
        // _delivery_timer_cb; one slot per poll, the next one is due 60 ms later at the earliest
        if (!m_DelTimer[ts] || *m_DelTimer[ts] > now)
            continue;
        m_DelTimer[ts].reset();
        if (!m_DelLc[ts])
            continue;
        DeliverSlot(ts, now);
    }
}

Clock CIpscVoice::NextDeadline() const
{
    Clock next = std::numeric_limits<Clock>::infinity();
    for (int ts = 1; ts <= 2; ts++)
        if (m_DelTimer[ts])
            next = std::min(next, *m_DelTimer[ts]);
    return next;
}

CIpscVoice::Frag CIpscVoice::TxEmb(int &embSrc, const std::optional<EmbLc> &voiceEmb, int pos, const Frag &dmrdFrag) const
{
    if (pos == 0)
        embSrc = EMB_UNDECIDED;
    if (pos < 1 || pos > 4)
        return Frag{};
    // deviation from ipsc_voice.py: instead of RYSEN's own alias schedule the embedded LC the DMRD carries
    // (urfd's talker alias, a GPS LC) goes out unchanged. The voice LC goes out for a superframe whose first
    // DMRD fragment is null, or when the repeater opted out of the alias (_send_alias), as RYSEN's _ta_emb
    // does then. The choice holds for all fragments of a superframe, so it never mixes two LCs.
    if (embSrc == EMB_UNDECIDED)
        embSrc = (m_SendAlias && !IsNull(dmrdFrag)) ? EMB_FROM_PEER : EMB_VOICE_LC;
    if (embSrc == EMB_FROM_PEER)
        return dmrdFrag;
    return voiceEmb ? (*voiceEmb)[pos - 1] : Frag{};
}

void CIpscVoice::Send(const Bytes &pkt) const
{
    if (m_Send)
        m_Send(pkt);
}

// how many slots ago the burst at the head of the queue was due, when its slot went out as silence (else 0)
int CIpscVoice::LateBy(int ts) const
{
    if (m_DelBuf[ts].empty() || m_DelConsecSynth[ts] == 0)
        return 0;
    const int back = (m_DelBurstPos[ts] - (m_DelBuf[ts].front().pos + m_DelPosOffset[ts]) % 6 + 6) % 6;
    return back >= 1 && back <= std::min(m_DelConsecSynth[ts], 5) ? back : 0;
}

void CIpscVoice::DeliverSlot(int ts, Clock now)
{
    const int pos = m_DelBurstPos[ts];
    if (m_DelBuf[ts].empty() && m_DelPendingTerm[ts])
    {
        SendPendingTerm(ts);
        return;
    }

    // deviation from ipsc_voice.py: a burst whose slot already went out as silence re-anchors the call on it.
    // It goes out now, in the next wire position, and every later burst keeps its distance to it (an offset
    // between the DMRD's superframe position and the wire's, so the wire still runs A..F); the cadence counts
    // from now. RYSEN keeps the burst at the head of the queue, where it blocks every later burst until
    // MAX_SYNTH_BURSTS ends the call: a source whose delay jumps by more than the buffered slots (a hotspot on
    // a mobile network, a tcd hiccup, urfd's echo a little slower than real time) had its call cut in two.
    // The silence slots stay in the call, no audio is lost and no new HEAD or call seq goes out.
    bool reanchored = false;
    if (const int late = LateBy(ts))
    {
        m_DelPosOffset[ts] = (m_DelPosOffset[ts] + late) % 6;
        reanchored = true;
    }

    // deviation from ipsc_voice.py: the first empty slot waits up to one slot for its burst before it goes
    // out as silence, so a source a little slower than 60 ms per burst or a burst late on the network slips
    // the cadence instead of a silence slot going out. RYSEN sends silence at once.
    if (m_DelBuf[ts].empty() && m_DelConsecSynth[ts] == 0)
    {
        if (!m_DelWaitFrom[ts])
            m_DelWaitFrom[ts] = now;
        const Clock giveUp = *m_DelWaitFrom[ts] + SLOT_INTERVAL_S;
        if (now < giveUp - 1e-6)
        {
            m_DelTimer[ts] = std::min(giveUp, now + LATE_BURST_POLL_S);
            return;
        }
    }
    const bool moved = reanchored || m_DelWaitFrom[ts].has_value();
    m_DelWaitFrom[ts].reset();

    std::optional<SQueued> queued;
    if (!m_DelBuf[ts].empty() && (m_DelBuf[ts].front().pos + m_DelPosOffset[ts]) % 6 == pos)
    {
        queued = m_DelBuf[ts].front();
        m_DelBuf[ts].pop_front();
    }

    if (!queued)
    {
        // deviation from ipsc_voice.py: the call ends after OUTBOUND_GAP_TIMEOUT_S without any burst (urfd's
        // stream timeout), not after MAX_SYNTH_BURSTS silence slots, which cut a call whose source fell behind
        ++m_DelConsecSynth[ts];
        if (now - m_DelLastArrival[ts] >= OUTBOUND_GAP_TIMEOUT_S - 1e-9)
        {
            SynthesizeStreamTerm(ts);
            return;
        }
    }
    else
        m_DelConsecSynth[ts] = 0;

    const Lc lc = *m_DelLc[ts];
    const uint32_t src = Get24(&lc[6]);
    const uint32_t dst = Get24(&lc[3]);
    const uint8_t callInfo = ts == 2 ? TS_CALL_MSK : 0x00;
    // the DMRD's embedded LC fragments fit their own position only: with an offset the superframe takes the
    // voice LC (a null fragment makes TxEmb choose it); a superframe already begun with the DMRD's fragments
    // has a silence slot with a null one anyway
    const Frag dmrdEmb = queued && m_DelPosOffset[ts] == 0 ? queued->emb : Frag{};
    const Bytes payload = BuildSlotVoicePayload(ts, pos, queued ? queued->ambe : AmbeSilenceIpsc(),
                                                TxEmb(m_DelEmbSrc[ts], m_DelEmbLc[ts], pos, dmrdEmb), lc,
                                                m_DelCc[ts].value_or(m_ColourCode));
    m_DelRtpTs[ts] += 480;
    const auto rtp = NextRtpHdr(ts, 0x5d);
    Send(BuildVoice(OutboundOpcode(ts), src, dst, callInfo, rtp, payload, m_DelStreamId[ts], m_DelPrivate[ts]));

    m_DelBurstPos[ts] = (pos + 1) % 6;
    // never catch up by firing overdue slots back to back after a late poll: keep the 60 ms wire cadence
    // and let the ordered queue absorb the delay; a slot that waited for its burst, or a call re-anchored on a
    // late one, moves the cadence
    m_DelNextSlot[ts] = moved ? now + SLOT_INTERVAL_S : PacedNextDeadline(m_DelNextSlot[ts], now);
    ArmDeliveryTimer(ts, now);
}

Bytes CIpscVoice::BuildTermPacket(int ts, const Lc &lc, uint32_t src, uint32_t dst)
{
    const uint8_t callInfo = ts == 2 ? (END_MSK | TS_CALL_MSK) : END_MSK;
    Bytes payload{VOICE_TERM};
    AppendIpscVoicePayload(payload, lc, VOICE_TERM, m_DelCc[ts].value_or(m_ColourCode));
    const auto rtp = NextRtpHdr(ts, 0x5e);
    return BuildVoice(OutboundOpcode(ts), src, dst, callInfo, rtp, payload, m_DelStreamId[ts], m_DelPrivate[ts]);
}

void CIpscVoice::SendPendingTerm(int ts)
{
    // VTERM only after the queued voice has drained at the normal cadence
    if (!m_DelPendingTerm[ts])
        return;
    const SPendingTerm t = *m_DelPendingTerm[ts];
    Send(BuildTermPacket(ts, t.lc, t.src, t.dst));
    ClearDeliveryTs(ts);
}

void CIpscVoice::CloseReplacedStream(int ts)
{
    // close the old call before a different DMRD stream replaces its state
    if (m_DelPendingTerm[ts])
        SendPendingTerm(ts);
    else
        SynthesizeStreamTerm(ts);
}

void CIpscVoice::TrimDeliveryBacklog(int ts)
{
    // bound the playout latency, dropping only complete old superframe tails
    auto &queue = m_DelBuf[ts];
    if (queue.size() <= MAX_DELIVERY_BACKLOG)
        return;
    while (queue.size() > MAX_DELIVERY_BACKLOG)
    {
        queue.pop_front();
        while (!queue.empty() && queue.front().pos != 0)
            queue.pop_front();
    }
    if (!queue.empty())
    {
        m_DelBurstPos[ts] = queue.front().pos;
        m_DelPosOffset[ts] = 0;
    }
}

void CIpscVoice::SynthesizeStreamTerm(int ts)
{
    if (!m_DelLc[ts])
        return;
    const Lc lc = *m_DelLc[ts];
    Send(BuildTermPacket(ts, lc, Get24(&lc[6]), Get24(&lc[3])));
    ClearDeliveryTs(ts);
}

void CIpscVoice::ClearDeliveryTs(int ts)
{
    CancelDeliveryTimer(ts);
    m_DelBuf[ts].clear();
    m_DelNextSlot[ts] = 0.0;
    m_DelBurstPos[ts] = 0;
    m_DelConsecSynth[ts] = 0;
    m_DelWaitFrom[ts].reset();
    m_DelPosOffset[ts] = 0;
    m_DelPendingTerm[ts].reset();
    m_DelHbpStream[ts].reset();
    m_DelLc[ts].reset();
    m_DelEmbLc[ts].reset();
    m_DelPrivate[ts] = false;
    m_DelEmbSrc[ts] = EMB_UNDECIDED;
    m_DelCc[ts].reset();
}

// deviation from ipsc_voice.py: handle_outbound returns the HEAD (and an unbuffered TERM) for the caller to
// send; here every packet goes out through the send callback, in the order RYSEN sends them
void CIpscVoice::HandleOutbound(const SDmrd &d, Clock now)
{
    const int ts = d.slot == 2 ? 2 : 1;
    const uint8_t frameType = d.frameType;
    const uint8_t dtype = d.dtypeVseq;
    const bool privateCall = d.unit;
    const uint32_t hbpStream = d.streamId;

    if (frameType == HBPF_DATA_SYNC && dtype == HBPF_SLT_VHEAD)
    {
        // pkt_gen sends 3 HEAD frames; one IPSC HEAD per stream is enough
        if (m_DelHbpStream[ts] == hbpStream && m_DelLc[ts])
            return;
        // a new call must never erase the prior stream's deferred TERM: close the old stream first,
        // its stale tail audio is dropped rather than interleaved across calls
        if (m_DelHbpStream[ts] && hbpStream != *m_DelHbpStream[ts] && m_DelLc[ts])
            CloseReplacedStream(ts);
        // deviation from ipsc_voice.py: the stream keeps the colour code it opens with, a colour code learned or
        // reloaded during the call applies to the next one (a repeated HEAD of the open stream returned above)
        m_DelCc[ts] = m_ColourCode;
        const Lc lc = DecodeLcFromDmrd(d);
        m_DelLc[ts] = lc;
        m_DelEmbLc[ts] = EmbeddedLcFragments(lc);
        m_DelPrivate[ts] = privateCall;
        if (m_DelHbpStream[ts] != hbpStream)
        {
            // new stream: fresh IPSC call seq; the first voice burst arms the delivery clock
            m_DelHbpStream[ts] = hbpStream;
            m_DelStreamCtr = uint8_t(m_DelStreamCtr + 1);
            m_DelStreamId[ts] = m_DelStreamCtr;
            CancelDeliveryTimer(ts);
            m_DelBuf[ts].clear();
            m_DelBurstPos[ts] = 0;
            m_DelConsecSynth[ts] = 0;
            m_DelWaitFrom[ts].reset();
            m_DelPosOffset[ts] = 0;
            m_DelPendingTerm[ts].reset();
            m_DelNextSlot[ts] = 0.0;
            m_DelRtpTs[ts] = 0;
            m_DelEmbSrc[ts] = EMB_UNDECIDED;
        }
        const uint8_t callInfo = ts == 2 ? TS_CALL_MSK : 0x00;
        Bytes payload{VOICE_HEAD};
        AppendIpscVoicePayload(payload, lc, VOICE_HEAD, *m_DelCc[ts]);
        const auto rtp = NextRtpHdr(ts, 0xdd);
        Send(BuildVoice(OutboundOpcode(ts), d.src, d.dst, callInfo, rtp, payload, m_DelStreamId[ts], privateCall));
        return;
    }

    if (frameType == HBPF_DATA_SYNC && dtype == HBPF_SLT_VTERM)
    {
        // a delayed VTERM of a replaced stream must not end the current call; without a stream there is
        // nothing to close
        if (!m_DelHbpStream[ts] || hbpStream != *m_DelHbpStream[ts])
            return;
        const Lc lc = m_DelLc[ts] ? *m_DelLc[ts] : DecodeLcFromDmrd(d);
        if (!m_DelBuf[ts].empty() || m_DelTimer[ts])
        {
            m_DelPendingTerm[ts] = SPendingTerm{lc, d.src, d.dst};
            if (!m_DelTimer[ts])
            {
                m_DelNextSlot[ts] = std::max(m_DelNextSlot[ts], now);
                ArmDeliveryTimer(ts, now);
            }
            return;
        }
        const Bytes pkt = BuildTermPacket(ts, lc, d.src, d.dst);
        ClearDeliveryTs(ts);
        Send(pkt);
        return;
    }

    if (frameType == HBPF_VOICE_SYNC || frameType == HBPF_VOICE)
    {
        // some networks begin with VOICESYNC and no VHEAD: the same stream boundary as on the HEAD path
        if (m_DelLc[ts] && m_DelHbpStream[ts] && *m_DelHbpStream[ts] != hbpStream)
            CloseReplacedStream(ts);

        if (!m_DelLc[ts])
        {
            const Lc lc = VoiceLc(d.dst, d.src, privateCall);
            m_DelLc[ts] = lc;
            m_DelEmbLc[ts] = EmbeddedLcFragments(lc);
            m_DelPrivate[ts] = privateCall;
            m_DelCc[ts] = m_ColourCode;
            m_DelHbpStream[ts] = hbpStream;
            m_DelStreamCtr = uint8_t(m_DelStreamCtr + 1);
            m_DelStreamId[ts] = m_DelStreamCtr;
        }

        const int curPos = DmrdVoicePosition(frameType, dtype);
        SQueued q;
        q.pos = uint8_t(curPos);
        q.ambe = ExtractAmbeFromDmrd(d.payload);
        if (curPos >= 1 && curPos <= 4)
            q.emb = DmrdEmbFragment(d.payload);
        m_DelBuf[ts].push_back(q);
        m_DelLastArrival[ts] = now;
        TrimDeliveryBacklog(ts);
        // an empty slot waiting for its burst, or a burst whose slot went out as silence, goes out at once
        if (m_DelTimer[ts] && (m_DelWaitFrom[ts] || LateBy(ts)))
            m_DelTimer[ts] = now;

        if (!m_DelTimer[ts] && m_DelNextSlot[ts] == 0.0)
        {
            m_DelBurstPos[ts] = curPos;
            m_DelConsecSynth[ts] = 0;
            m_DelNextSlot[ts] = now + JITTER_BUFFER_DEPTH * SLOT_INTERVAL_S;
            ArmDeliveryTimer(ts, now);
        }
    }
}

std::optional<Bytes> CIpscVoice::Encode(const SDmrd &d)
{
    const int ts = d.slot == 2 ? 2 : 1;
    const uint8_t frameType = d.frameType;
    const uint8_t dtype = d.dtypeVseq;
    const bool privateCall = d.unit;
    const uint32_t hbpStream = d.streamId;

    if (frameType == HBPF_DATA_SYNC && dtype == HBPF_SLT_VHEAD)
    {
        // call_seq 0 is a real assignment after the counter wraps
        if (m_DelHbpStream[ts] == hbpStream)
            return std::nullopt;
        m_DelHbpStream[ts] = hbpStream;
        const Lc lc = DecodeLcFromDmrd(d);
        m_DelStreamCtr = uint8_t(m_DelStreamCtr + 1);
        m_DelStreamId[ts] = m_DelStreamCtr;
        m_DelPrivate[ts] = privateCall;
        m_DelRtpTs[ts] = 0;
        m_DelCc[ts] = m_ColourCode;
        const uint8_t callInfo = ts == 2 ? TS_CALL_MSK : 0x00;
        Bytes payload{VOICE_HEAD};
        AppendIpscVoicePayload(payload, lc, VOICE_HEAD, *m_DelCc[ts]);
        const auto rtp = NextRtpHdr(ts, 0xdd);
        return BuildVoice(privateCall ? PRIVATE_VOICE : GROUP_VOICE, d.src, d.dst, callInfo, rtp, payload,
                          m_DelStreamId[ts], privateCall);
    }

    if (frameType == HBPF_DATA_SYNC && dtype == HBPF_SLT_VTERM)
    {
        const Lc lc = DecodeLcFromDmrd(d);
        const uint8_t callInfo = ts == 2 ? (END_MSK | TS_CALL_MSK) : END_MSK;
        Bytes payload{VOICE_TERM};
        AppendIpscVoicePayload(payload, lc, VOICE_TERM, m_DelCc[ts].value_or(m_ColourCode));
        const auto rtp = NextRtpHdr(ts, 0x5e);
        Bytes pkt = BuildVoice(OutboundOpcode(ts), d.src, d.dst, callInfo, rtp, payload, m_DelStreamId[ts],
                               m_DelPrivate[ts]);
        ClearDeliveryTs(ts);
        return pkt;
    }

    if ((frameType == HBPF_VOICE_SYNC && dtype == 0) || (frameType == HBPF_VOICE && dtype >= 1 && dtype <= 5))
    {
        const Lc lc = VoiceLc(d.dst, d.src, privateCall);
        const int pos = DmrdVoicePosition(frameType, dtype);
        const Frag emb = TxEmb(m_DelEmbSrc[ts], EmbeddedLcFragments(lc), pos, DmrdEmbFragment(d.payload));
        // a header that wrapped onto call_seq 0 has set the stream already; only a burst before any header
        // still needs a seq
        if (!m_DelHbpStream[ts] && m_DelStreamId[ts] == 0)
        {
            m_DelStreamCtr = uint8_t(m_DelStreamCtr + 1);
            m_DelStreamId[ts] = m_DelStreamCtr;
        }
        if (privateCall)
            m_DelPrivate[ts] = true;
        // a stream without a header pins its colour code at its first burst
        if (!m_DelCc[ts])
            m_DelCc[ts] = m_ColourCode;
        const Bytes payload = BuildSlotVoicePayload(ts, pos, ExtractAmbeFromDmrd(d.payload), emb, lc, *m_DelCc[ts]);
        const uint8_t callInfo = ts == 2 ? TS_CALL_MSK : 0x00;
        if (pos == 0)
            m_DelRtpTs[ts] = 0;
        m_DelRtpTs[ts] += 480;
        const auto rtp = NextRtpHdr(ts, 0x5d);
        return BuildVoice(OutboundOpcode(ts), d.src, d.dst, callInfo, rtp, payload, m_DelStreamId[ts],
                          m_DelPrivate[ts]);
    }

    return std::nullopt;
}

RPT_NS_END
