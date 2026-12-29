#!/usr/bin/env python3
"""A Hytera IP Multi-Site repeater (an RD985 as Slave) for urfd's Hytera master, for test_hytera.py.

Built from RYSEN (https://github.com/ShaYmez/RYSEN, GPLv3 or later) at commit 4af599c:
hytera_const.py (P2P markers, media layout, slot markers, the RDAC requests), hytera_master.py
(registration, service startup and redirect, the RD985's second registration, keep-alives,
P2P pings, HMTP), hytera_voice.py (the 72 byte media body, the pair-swapped payload),
hytera_rdac_meta.py (HRNP checksum, the RSSI poll and reply, the D6 call state event) and its
tests/ (test_hytera_phase1.py: the captured registration and DMR startup, test_hytera_inbound.py:
the 13 responses of test_rdac_metadata_is_published_after_full_exchange and the IPSC2 RSSI
capture, tests/fixtures/hytera: the media templates).
Copyright (C) 2026 Shane Daley, M0VUB <shane@freestar.network>

RYSEN is a master; this is the other end of its wire, a repeater:
- start(): the captured registration (P2P socket), the DMR and RDAC startups (from their own
  sockets), the redirect ports, the second registration an RD985 sends after the redirects,
  then 00 on the DMR and RDAC ports, which starts the master's RDAC exchange;
- the RDAC answers from a table keyed by the requests of hytera_const.py, the 13 responses of
  RYSEN's test in their order: the repeater's ID, callsign, firmware, hardware, serial and
  channel;
- keep-alives every 5 s: 00 on DMR and RDAC (the master answers 41), a P2P ping;
- voice: header, bursts A..F and terminator as 72 byte media built on the normal_ts1.hex
  capture lines, the 33 byte bursts from the e2e suite's DMR burst builder (clients.dmr);
- HMTP (an HR1065 without RDAC): the registration only, media as HMTP + body on the P2P socket;
- live RSSI: the D6 call state event, then a reply to every RSSI poll of the master;
- a receive thread that collects the calls the master sends (Call).

Playback mode (the CLI, run in a container by run_hytera.sh): it registers and replays every
group call it receives on TS2 TG 9002, 2 s after the call's terminator, as DMRlink's
GROUP_REPEAT (playback.py) does. It needs no e2e suite: it replays the received bytes.

The vectors: load_hex(name) reads $HYTERA_VECTORS/<name> (tests/vectors/hytera, RYSEN's
captures with made-up IDs, see its README).
"""
import argparse
import os
import queue
import select
import socket
import struct
import sys
import threading
import time
from dataclasses import dataclass, field

# ------------------------------------------------------------------ RYSEN hytera_const.py

DEFAULT_P2P_PORT = 50000
P2P_REGISTRATION = 0x10
P2P_DMR_STARTUP = 0x11
P2P_RDAC_STARTUP = 0x12
P2P_COMMAND_TYPE_OFFSET = 20
P2P_COMMAND_REPLY = 0x50
P2P_REDIRECT_ID = 0x0B
P2P_PING_MARKER = bytes([0x0A, 0x00, 0x00, 0x00, 0x14])

# the captured registration and its reply, the captured DMR startup
# (RYSEN tests/test_hytera_phase1.py test_a90203_registration_matches_ipsc2_capture,
# test_a90203_dmr_redirect_matches_ipsc2_capture)
REGISTRATION = bytes.fromhex("50325038010000001400000001ff11420000000010000000")
REGISTRATION_REPLY = bytes.fromhex("5032503802000000140000000101015a000000001000000001")
DMR_STARTUP = bytes.fromhex("503250380100000014000000020111020000000011000000")
# the RDAC startup: the same bytes with the command type 0x12
RDAC_STARTUP = DMR_STARTUP[:P2P_COMMAND_TYPE_OFFSET] + bytes([P2P_RDAC_STARTUP]) + DMR_STARTUP[P2P_COMMAND_TYPE_OFFSET + 1:]
# the P2P ping (hytera_const.py is_p2p_ping: the marker at 4, at least 15 bytes)
P2P_PING = b"P2P8" + P2P_PING_MARKER + bytes(11)

HMTP_PREFIX = b"HMTP"
HMTP_ROUTED_PREFIX = b"HMTPP2P1"
MEDIA_LEN = 72

MEDIA_SEQUENCE_OFFSET = 4
MEDIA_PACKET_TYPE_OFFSET = 8
MEDIA_ROUTING_TS_OFFSET = 12
MEDIA_TIMESLOT_OFFSET = 16
MEDIA_SLOT_TYPE_OFFSET = 18
MEDIA_COLOR_CODE_OFFSET = 20     # the colour code in each nibble (1111 on colour code 1, 5555 on 5)
MEDIA_PAYLOAD_OFFSET = 26
MEDIA_PAYLOAD_LEN = 34
MEDIA_CALL_TYPE_OFFSET = 62
MEDIA_DESTINATION_OFFSET = 63
MEDIA_SOURCE_OFFSET = 67

TIMESLOT_1 = b"\x11\x11"
TIMESLOT_2 = b"\x22\x22"
CALL_PRIVATE = 0x00
CALL_GROUP = 0x01

SLOT_VOICE_LC_HEADER = 0x1111
SLOT_VOICE_LC_TERMINATOR = 0x2222
SLOT_VOICE = [0x7777, 0x8888, 0x9999, 0xAAAA, 0xBBBB, 0xCCCC]    # bursts A..F
SLOT_DATA = {3: 0x3333, 6: 0x4444, 7: 0x5555, 8: 0x6666}         # by the data type of the burst
SLOT_WAKEUP = 0xDDDD
SLOT_HYTERA_SYNC = 0xEEEE

RDAC_ID_RESPONSE_PREFIX = bytes.fromhex("7e040000")
RDAC_STEP0_REQUEST = bytes.fromhex("7e0400fe20100000000c60e1")
RDAC_STEP0_RESPONSE = bytes.fromhex("7e0400fd")
RDAC_STEP1_REQUEST = bytes.fromhex("7e0400002010000100189b6002040005006400000001c403")
RDAC_STEP1_RESPONSE = bytes.fromhex("7e040010")
RDAC_STEP3_REQUEST = bytes.fromhex("7e04001020100001000c61ce")
RDAC_STEP4_REQUEST_1 = bytes.fromhex("7e04001020100002000c61cd")
RDAC_STEP4_REQUEST_2 = bytes.fromhex("7e04000020100002001958a002d4020600640000000200f003")
RDAC_STEP6_REQUEST_1 = bytes.fromhex("7e04001020100003000c61cc")
RDAC_STEP6_REQUEST_2 = bytes.fromhex("7e040000201000030019738402d68206000064000000026e03")
RDAC_STEP7_REQUEST = bytes.fromhex("7e040000201000040019579f02d4020600640000000201ef03")
RDAC_STEP10_REQUEST = bytes.fromhex("7e0400002010001500189c4b02050005006400000001c303")
RDAC_STEP12_REQUEST_1 = bytes.fromhex("7e04001020100015000c61ba")
RDAC_STEP12_REQUEST_2 = bytes.fromhex("7e0400fb20100016000c60ce")
RDAC_STEP12_RESPONSE = bytes.fromhex("7e0400fa")

# ------------------------------------------------------------------ RYSEN hytera_rdac_meta.py

HRNP_SEQUENCE_OFFSET = 6
HRNP_CHECKSUM_OFFSET = 10
RDAC_RSSI_REQUEST_BODY = bytes.fromhex("02d40206006400000001807103")
RDAC_RSSI_TS1_OFFSET = 26
RDAC_RSSI_TS2_OFFSET = 30
# the RSSI reply and the D6 call state event of the IPSC2 capture (RYSEN
# tests/test_hytera_inbound.py test_rdac_rssi_poll_matches_ipsc2_and_stamps_the_busy_slot);
# the capture has a made-up repeater ID, 123461, at 18 (reply) and 17 (event), replaced by this repeater's
RDAC_RSSI_REPLY_CAPTURE = bytes.fromhex("7e04000010200006002203e402d4820f000045e201000180000048c300008ec2c903")
RDAC_CALL_STATE_CAPTURE = bytes.fromhex("7e040000102000050019866f02d602060045e2010002012903")

KEEPALIVE_INTERVAL = 5.0
SLOT_INTERVAL = 0.060
PLAYBACK_PAUSE = 2.0        # as DMRlink's playback.py: the call comes back 2 s after its end
PLAYBACK_TG = 9002
PLAYBACK_TS = 2


def load_hex(name):
    """The packets of a capture file of $HYTERA_VECTORS (one hex packet per line, # comments)."""
    path = os.path.join(os.environ.get("HYTERA_VECTORS", "/vectors"), name)
    out = []
    with open(path) as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#"):
                out.append(bytes.fromhex(line))
    return out


def hrnp_checksum(packet):
    """hytera_rdac_meta.py hrnp_checksum: the ones' complement sum of the 16 bit words, the
    checksum field taken as zero."""
    data = bytearray(packet)
    data[HRNP_CHECKSUM_OFFSET:HRNP_CHECKSUM_OFFSET + 2] = b"\x00\x00"
    if len(data) % 2:
        data.append(0)
    total = sum((data[i] << 8) | data[i + 1] for i in range(0, len(data), 2))
    while total > 0xFFFF:
        total = (total & 0xFFFF) + (total >> 16)
    return ~total & 0xFFFF


def with_checksum(packet):
    p = bytearray(packet)
    p[HRNP_CHECKSUM_OFFSET:HRNP_CHECKSUM_OFFSET + 2] = hrnp_checksum(p).to_bytes(2, "big")
    return bytes(p)


def dbm_half(dbm):
    """The high half of the little endian float32 of a level in dBm (the reply's slot fields)."""
    return struct.pack("<f", float(dbm))[2:4]


def utf16_field(text, size):
    return text.encode("utf-16le")[:size].ljust(size, b"\x00")


def rdac_identity(repeater_id, callsign):
    """The 216 byte identity response, built as RYSEN's test does (fields as in the RD985 capture)."""
    p = bytearray(RDAC_ID_RESPONSE_PREFIX + bytes(212))
    p[18:21] = repeater_id.to_bytes(3, "little")
    p[56:88] = utf16_field("A9.00.00.000", 32)
    p[88:108] = utf16_field(callsign, 20)
    p[120:184] = utf16_field("RD985-00000000-000000-U1-0-A", 64)
    p[184:216] = utf16_field("0000000001", 32)
    return bytes(p)


def rdac_channel(tx_hz=439500000, rx_hz=430500000):
    p = bytearray(RDAC_ID_RESPONSE_PREFIX + bytes(40))
    p[26] = 3
    p[29:33] = tx_hz.to_bytes(4, "little")
    p[33:37] = rx_hz.to_bytes(4, "little")
    return bytes(p)


def rdac_table(repeater_id, callsign):
    """Request -> responses. In order of the master's requests they are the 13 responses of
    RYSEN test_rdac_metadata_is_published_after_full_exchange (the first, 00, is the keep-alive
    that starts the exchange)."""
    ack = RDAC_STEP1_RESPONSE
    identity = rdac_identity(repeater_id, callsign)
    channel = rdac_channel()
    return {
        RDAC_STEP0_REQUEST: [RDAC_STEP0_RESPONSE],
        RDAC_STEP1_REQUEST: [ack, identity],
        RDAC_STEP3_REQUEST: [RDAC_ID_RESPONSE_PREFIX],
        RDAC_STEP4_REQUEST_1: [],
        RDAC_STEP4_REQUEST_2: [ack, identity],
        RDAC_STEP6_REQUEST_1: [],
        RDAC_STEP6_REQUEST_2: [ack],
        RDAC_STEP7_REQUEST: [ack, channel],
        RDAC_STEP10_REQUEST: [ack, channel],
        RDAC_STEP12_REQUEST_1: [],
        # the master keeps the session open and never sends this (HyteraRdac.cpp step 12)
        RDAC_STEP12_REQUEST_2: [RDAC_STEP12_RESPONSE],
    }


def unwrap_hmtp(data):
    if data.startswith(HMTP_ROUTED_PREFIX) and len(data) == 14 + MEDIA_LEN:
        return data[14:]
    if data.startswith(HMTP_PREFIX) and len(data) == 4 + MEDIA_LEN:
        return data[4:]
    return None


def payload_to_burst(payload34):
    """hytera_voice.py hytera_payload_to_dmrd: the pairs swapped back, 33 bytes."""
    return bytes(payload34[i ^ 1] for i in range(33))


def burst_to_payload(burst33):
    """hytera_voice.py dmrd_payload_to_hytera with quality 0: 32 bytes pair-swapped, the
    quality byte (0), the last burst byte."""
    return bytes(burst33[i ^ 1] for i in range(32)) + b"\x00" + burst33[32:33]


def recolour_media(p, cc):
    """A 72 byte media body on colour code cc: the field at offset 20 (unless zero), the slot type of a
    header or terminator, the EMB of a voice burst B..F, encoded again; the AMBE stays."""
    dmr = _dmr()
    b = bytearray(p)
    if b[MEDIA_COLOR_CODE_OFFSET:MEDIA_COLOR_CODE_OFFSET + 2] != b"\x00\x00":
        b[MEDIA_COLOR_CODE_OFFSET:MEDIA_COLOR_CODE_OFFSET + 2] = bytes([cc << 4 | cc]) * 2
    slot = int.from_bytes(b[MEDIA_SLOT_TYPE_OFFSET:MEDIA_SLOT_TYPE_OFFSET + 2], "big")
    bits = dmr.to_bits(payload_to_burst(b[MEDIA_PAYLOAD_OFFSET:MEDIA_PAYLOAD_OFFSET + MEDIA_PAYLOAD_LEN]))
    if slot in (SLOT_VOICE_LC_HEADER, SLOT_VOICE_LC_TERMINATOR):
        _, dt, _ = dmr.golay2087_decode(bits[98:108] + bits[156:166])
        st = dmr.golay2087_bits(cc, dt)
        bits[98:108], bits[156:166] = st[:10], st[10:]
    elif slot in SLOT_VOICE[1:]:
        _, pi, lcss, _ = dmr.emb_decode(bits[108:116] + bits[148:156])
        emb = dmr.emb_bits(cc, pi, lcss)
        bits[108:116], bits[148:156] = emb[:8], emb[8:]
    else:
        return bytes(b)
    quality = b[MEDIA_PAYLOAD_OFFSET + 32]
    b[MEDIA_PAYLOAD_OFFSET:MEDIA_PAYLOAD_OFFSET + MEDIA_PAYLOAD_LEN] = (
        burst_to_payload(dmr.from_bits(bits))[:32] + bytes([quality]) + dmr.from_bits(bits)[32:33])
    return bytes(b)


def media_ids(p):
    dst = int.from_bytes(p[MEDIA_DESTINATION_OFFSET:MEDIA_DESTINATION_OFFSET + 4], "little") >> 8
    src = int.from_bytes(p[MEDIA_SOURCE_OFFSET:MEDIA_SOURCE_OFFSET + 4], "little") >> 8
    return src, dst


def _dmr():
    """The e2e suite's DMR helpers (clients.dmr), only where the suite is (the runner)."""
    from clients import dmr
    return dmr


@dataclass
class Call:
    """One call the master sent this repeater."""
    src: int = 0
    dst: int = 0
    ts: int = 0
    private: bool = False
    header: bool = False             # a 1111 voice LC header came
    term: bool = False               # a 2222 terminator came
    sync_start: bool = False         # the call began with an EEEE call start (no header)
    head_lc: dict = field(default_factory=dict)
    head_cc: int = None
    term_lc: dict = field(default_factory=dict)
    term_cc: int = None
    emb_ccs: set = field(default_factory=set)        # colour codes of the EMBs of bursts B..F
    field_ccs: set = field(default_factory=set)      # the field at offset 20 of each packet, as hex
    t_head: float = None
    t_term: float = None
    frames: list = field(default_factory=list)       # 72 bit AMBE frames, 3 per burst
    arrivals: list = field(default_factory=list)     # monotonic arrival time of each voice burst
    slots: list = field(default_factory=list)        # slot marker of each packet
    t_start: float = 0.0
    t_end: float = 0.0
    talker_alias: str = None
    emb_voice_lcs: list = field(default_factory=list)    # (superframe, src, dst) of the embedded voice LCs
    lengths: list = field(default_factory=list)      # datagram length of each packet (76: HMTP)
    raw: list = field(default_factory=list)          # the 72 byte media bodies


class HyteraRepeater:
    """A Hytera repeater of urfd's Hytera master:

        r = HyteraRepeater(host, repeater_id=123456, callsign="Q0APA")
        r.start()                          # registered, redirected, RDAC answered
        r.send_call(1234567, 9001, 1, frames)
        calls = r.calls_received(5.0)
        r.close()
    """

    def __init__(self, master_ip, p2p_port=DEFAULT_P2P_PORT, repeater_id=123456, callsign="Q0APA",
                 hmtp=False, rdac=True, decode=True, log=None, cc=1):
        self.master_ip = master_ip
        self.cc = cc                         # the colour code of what this repeater transmits
        self.p2p_port = p2p_port
        self.repeater_id = repeater_id
        self.callsign = callsign
        self.hmtp = hmtp
        self.rdac = rdac and not hmtp
        self.decode = decode
        self.log = log or (lambda text: None)
        self.lock = threading.Lock()
        self.socks = {}
        self.running = False
        self.thread = None
        self.ctl = queue.Queue()             # P2P control packets (registration replies, redirects)
        self.dmr_port = None                 # the master's redirect ports
        self.rdac_port = None
        self.reg_replies = []
        self.keepalives = True
        self.last_ka = 0.0
        self.ka_replies = {"dmr": 0, "rdac": 0, "p2p": 0}
        self.rdac_rx = []                    # every RDAC packet of the master
        self.rdac_sent = []                  # every RDAC response of this repeater
        self.rdac_done = False
        self.rssi_dbm = None                 # (ts1, ts2) answered to the master's polls
        self.rssi_polls = 0
        self.hrnp_seq = 0x100
        self.seq = 0                         # media wire sequence, +1 per packet
        self.calls = []
        self.cur = {}                        # ts -> Call being received
        self.coll = {}                       # ts -> (EmbeddedCollector, talker alias blocks, superframe)
        self.last_rx = 0.0
        self.unknown = []
        self.data = []                     # (time, media body) of data
        self.tx_lock = threading.Lock()    # of seq: calls on both slots are built in threads of their own
        self.on_call = None                  # callback(Call) at a terminator (playback)
        self.templates = None

    # ------------------------------------------------------------ sockets
    def _open(self):
        for name in ("p2p", "dmr", "rdac"):
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.bind(("0.0.0.0", 0))
            self.socks[name] = s
        self.running = True
        self.thread = threading.Thread(target=self._rx_loop, daemon=True, name=f"hytera-{self.repeater_id}")
        self.thread.start()

    def port(self, name):
        return self.socks[name].getsockname()[1]

    def _send(self, name, data, port):
        try:
            self.socks[name].sendto(data, (self.master_ip, port))
        except OSError:
            pass

    def _wait_ctl(self, pred, timeout):
        end = time.monotonic() + timeout
        while True:
            left = end - time.monotonic()
            if left <= 0:
                return None
            try:
                p = self.ctl.get(timeout=left)
            except queue.Empty:
                return None
            if pred(p):
                return p

    # ------------------------------------------------------------ registration
    def start(self, timeout=3.0):
        """Registers; True when the master answered the registration (and the redirects)."""
        if not self.running:
            self._open()
        self.ctl = queue.Queue()
        self.rdac_done = False
        self.keepalives = True
        self._send("p2p", REGISTRATION, self.p2p_port)
        r = self._wait_ctl(lambda p: p[3] == 0x38 and p[P2P_COMMAND_TYPE_OFFSET] == P2P_REGISTRATION, timeout)
        if r is None:
            return False
        self.reg_replies.append(r)
        # deviation from RYSEN's HR1065 capture (tests/fixtures/hytera/hr1065_hmtp.hex holds its media only, not
        # its negotiation): the simulated HR1065 without RDAC registers on P2P only and sends no DMR or RDAC
        # startup; a real one may also negotiate DMR service, which the master answers with a pair as for an RD985
        if not self.hmtp:
            # the RD985 sends the startup from the service's source port; the master answers on P2P
            self.dmr_port = self._startup("dmr", DMR_STARTUP, timeout)
            if self.dmr_port is None:
                return False
            if self.rdac:
                self.rdac_port = self._startup("rdac", RDAC_STARTUP, timeout)
                if self.rdac_port is None:
                    return False
            # the RD985's second registration after the redirects (hytera_master.py
            # is_expected_service_followup_registration: it keeps the negotiated session)
            self._send("p2p", REGISTRATION, self.p2p_port)
            r = self._wait_ctl(lambda p: p[3] == 0x38 and p[P2P_COMMAND_TYPE_OFFSET] == P2P_REGISTRATION, timeout)
            if r is None:
                return False
            self.reg_replies.append(r)
        self.log(f"registered: id {self.repeater_id} callsign {self.callsign} redirect DMR {self.dmr_port} "
                 f"RDAC {self.rdac_port} hmtp {self.hmtp}")
        self._keepalive(force=True)
        return True

    def _startup(self, name, packet, timeout):
        self._send(name, packet, self.p2p_port)
        kind = packet[P2P_COMMAND_TYPE_OFFSET]
        r = self._wait_ctl(lambda p: p[3] == P2P_COMMAND_REPLY and p[4] == P2P_REDIRECT_ID
                           and p[P2P_COMMAND_TYPE_OFFSET] == kind, timeout)
        return None if r is None else int.from_bytes(r[-2:], "little")

    def stop_keepalives(self):
        self.keepalives = False

    def close(self):
        self.running = False
        if self.thread:
            self.thread.join(timeout=2)
        for s in self.socks.values():
            try:
                s.close()
            except OSError:
                pass
        self.socks = {}
        self.thread = None

    def _keepalive(self, force=False):
        if not self.keepalives or (not force and time.monotonic() - self.last_ka < KEEPALIVE_INTERVAL):
            return
        self.last_ka = time.monotonic()
        if self.dmr_port and not self.hmtp:
            self._send("dmr", b"\x00", self.dmr_port)
        if self.rdac_port and self.rdac:
            self._send("rdac", b"\x00", self.rdac_port)
        self._send("p2p", P2P_PING, self.p2p_port)

    # ------------------------------------------------------------ receive
    def _rx_loop(self):
        names = {s.fileno(): n for n, s in self.socks.items()}
        socks = list(self.socks.values())
        while self.running:
            try:
                r, _, _ = select.select(socks, [], [], 0.1)
            except (OSError, ValueError):
                break
            for s in r:
                try:
                    data, addr = s.recvfrom(4096)
                except OSError:
                    continue
                try:
                    self._dispatch(names[s.fileno()], data)
                except Exception as e:      # keep the thread alive, note it
                    with self.lock:
                        self.unknown.append(f"error {e!r}")
            self._keepalive()

    def _dispatch(self, name, data):
        if name == "p2p":
            media = unwrap_hmtp(data)
            if media is not None:
                self._media(media, len(data))
            elif len(data) >= 15 and data[4:9] == P2P_PING_MARKER:
                self.ka_replies["p2p"] += 1
            elif len(data) > P2P_COMMAND_TYPE_OFFSET and data[:3] == b"P2P":
                self.ctl.put(data)
            else:
                with self.lock:
                    self.unknown.append(f"p2p {data[:12].hex()} len {len(data)}")
        elif name == "dmr":
            if data == b"\x41":
                self.ka_replies["dmr"] += 1
            elif len(data) == MEDIA_LEN:
                self._media(data, len(data))
            else:
                with self.lock:
                    self.unknown.append(f"dmr {data[:12].hex()} len {len(data)}")
        else:
            self._rdac(data)

    def _rdac(self, data):
        if data == b"\x41":
            self.ka_replies["rdac"] += 1
            return
        with self.lock:
            self.rdac_rx.append(data)
        if (len(data) == 12 + len(RDAC_RSSI_REQUEST_BODY) and data[:4] == RDAC_ID_RESPONSE_PREFIX
                and data[12:] == RDAC_RSSI_REQUEST_BODY):
            self.rssi_polls += 1
            if self.rssi_dbm is not None:
                self._send("rdac", self._rssi_reply(data[HRNP_SEQUENCE_OFFSET:HRNP_SEQUENCE_OFFSET + 2]),
                           self.rdac_port)
            return
        if self.rdac_done:
            # the master's HRNP acks (of the D6 event, of an RSSI reply) have the form of some
            # exchange requests: after the exchange they are no requests
            return
        responses = rdac_table(self.repeater_id, self.callsign).get(bytes(data))
        if responses is None:
            return
        if data == RDAC_STEP12_REQUEST_1:
            self.rdac_done = True
        for r in responses:
            self.rdac_sent.append(r)
            self._send("rdac", r, self.rdac_port)

    def _rssi_reply(self, seq2):
        p = bytearray(RDAC_RSSI_REPLY_CAPTURE)
        p[HRNP_SEQUENCE_OFFSET:HRNP_SEQUENCE_OFFSET + 2] = seq2
        p[18:21] = self.repeater_id.to_bytes(3, "little")
        p[RDAC_RSSI_TS1_OFFSET:RDAC_RSSI_TS1_OFFSET + 2] = dbm_half(self.rssi_dbm[0])
        p[RDAC_RSSI_TS2_OFFSET:RDAC_RSSI_TS2_OFFSET + 2] = dbm_half(self.rssi_dbm[1])
        return with_checksum(p)

    def rssi(self, ts1_dbm, ts2_dbm):
        """The D6 call state event (a call is on air: the master polls RSSI), then the levels
        for the master's polls."""
        self.rssi_dbm = (ts1_dbm, ts2_dbm)
        p = bytearray(RDAC_CALL_STATE_CAPTURE)
        self.hrnp_seq = (self.hrnp_seq + 1) & 0xFFFF
        p[HRNP_SEQUENCE_OFFSET:HRNP_SEQUENCE_OFFSET + 2] = self.hrnp_seq.to_bytes(2, "big")
        p[17:20] = self.repeater_id.to_bytes(3, "little")
        assert len(p) == 25 and p[12:15] == b"\x02\xd6\x02" and p[-3] == 1
        self._send("rdac", with_checksum(p), self.rdac_port)

    def _media(self, p, length):
        now = time.monotonic()
        slot = int.from_bytes(p[MEDIA_SLOT_TYPE_OFFSET:MEDIA_SLOT_TYPE_OFFSET + 2], "big")
        tsm = p[MEDIA_TIMESLOT_OFFSET:MEDIA_TIMESLOT_OFFSET + 2]
        ts = 1 if tsm == TIMESLOT_1 else (2 if tsm == TIMESLOT_2 else 0)
        src, dst = media_ids(p)
        private = p[MEDIA_CALL_TYPE_OFFSET] == CALL_PRIVATE
        done = None
        if slot in SLOT_DATA.values():
            with self.lock:
                self.data.append((now, bytes(p)))
            return
        with self.lock:
            self.last_rx = now
            c = self.cur.get(ts)
            new = slot in (SLOT_VOICE_LC_HEADER, SLOT_HYTERA_SYNC) or c is None
            if new and c is not None and slot == SLOT_VOICE_LC_HEADER and c.header and not c.frames:
                new = False          # a repeated header
            if new:
                if c is not None:
                    self.calls.append(c)
                c = Call(src=src, dst=dst, ts=ts, private=private, t_start=now, t_end=now)
                self.cur[ts] = c
                self.coll[ts] = [None, {}, -1]
            c.slots.append(slot)
            c.lengths.append(length)
            c.raw.append(bytes(p))
            c.field_ccs.add(bytes(p[MEDIA_COLOR_CODE_OFFSET:MEDIA_COLOR_CODE_OFFSET + 2]).hex())
            c.t_end = now
            burst = payload_to_burst(p[MEDIA_PAYLOAD_OFFSET:MEDIA_PAYLOAD_OFFSET + MEDIA_PAYLOAD_LEN])
            if slot == SLOT_VOICE_LC_HEADER:
                c.header = True
                c.t_head = now
                if self.decode:
                    lc12, _, cc, _, _ = _dmr().parse_data_burst(burst)
                    c.head_lc, c.head_cc = _dmr().parse_lc(lc12), cc
            elif slot == SLOT_HYTERA_SYNC:
                c.sync_start = True
            elif slot == SLOT_VOICE_LC_TERMINATOR:
                c.term = True
                c.t_term = now
                if self.decode:
                    lc12, _, cc, _, _ = _dmr().parse_data_burst(burst)
                    c.term_lc, c.term_cc = _dmr().parse_lc(lc12), cc
                self.calls.append(c)
                self.cur[ts] = None
                done = c
            elif slot in SLOT_VOICE:
                c.arrivals.append(now)
                if self.decode:
                    self._voice(c, ts, SLOT_VOICE.index(slot), burst)
            else:
                self.unknown.append(f"slot {slot:#06x}")
        if done is not None and self.on_call is not None:
            self.on_call(done)

    def _voice(self, c, ts, n, burst):
        dmr = _dmr()
        frames, mid = dmr.split_voice_burst(burst)
        c.frames += frames
        st = self.coll[ts]
        if st[0] is None:
            st[0] = dmr.EmbeddedCollector()
        if n == 0:
            st[2] += 1
            return
        emb_cc, _, lcss, _ = dmr.emb_decode(mid[:8] + mid[40:])
        c.emb_ccs.add(emb_cc)
        lc = st[0].push(lcss, mid[8:40]) if 1 <= n <= 4 else None
        if lc is None:
            return
        flco = lc[0] & 0x3F
        if flco in (dmr.FLCO_GROUP, dmr.FLCO_PRIVATE):
            x = dmr.parse_lc(lc)
            c.emb_voice_lcs.append((st[2], x["src"], x["dst"]))
        elif dmr.FLCO_TA_HEADER <= flco <= dmr.FLCO_TA_HEADER + 3:
            st[1][flco - dmr.FLCO_TA_HEADER] = lc
            text, complete = dmr.talker_alias_text(st[1])
            if text is not None and complete:
                c.talker_alias = text

    def calls_received(self, timeout=10.0, quiet=1.5):
        """The calls received since the last call of this, once nothing arrived for `quiet`
        seconds after the last of them ended (or `timeout` passed); clears the list."""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            with self.lock:
                busy = any(c is not None for c in self.cur.values())
                have = bool(self.calls) or busy
                last = self.last_rx
            if have and time.monotonic() - last >= quiet + (1.0 if busy else 0.0):
                break
            time.sleep(0.05)
        with self.lock:
            for ts, c in list(self.cur.items()):
                if c is not None:
                    self.calls.append(c)
                    self.cur[ts] = None
            out = sorted(self.calls, key=lambda c: c.t_start)
            self.calls = []
        return out

    def clear(self):
        with self.lock:
            self.calls = []
            self.cur = {}
            self.data = []

    # ------------------------------------------------------------ transmit
    def _media_out(self, body):
        if self.hmtp:
            self._send("p2p", HMTP_PREFIX + body, self.p2p_port)
        else:
            self._send("dmr", body, self.dmr_port)

    def _template(self, slot):
        if self.templates is None:
            # one capture line per slot marker: 1111, 7777 .. CCCC, 2222; the capture is on colour code 1,
            # another colour code is encoded into it
            self.templates = {int.from_bytes(p[18:20], "big"): p if self.cc == 1 else recolour_media(p, self.cc)
                              for p in load_hex("normal_ts1.hex")}
        return self.templates[slot]

    def media(self, slot, ts, src, dst, burst33, private=False):
        """A 72 byte media body on the capture line of the slot marker: the sequence, the slot,
        the payload and the IDs replaced."""
        p = bytearray(self._template(slot))
        self.seq = (self.seq + 1) & 0xFFFFFFFF
        p[MEDIA_SEQUENCE_OFFSET:MEDIA_SEQUENCE_OFFSET + 4] = self.seq.to_bytes(4, "little")
        p[MEDIA_ROUTING_TS_OFFSET] = ts
        p[MEDIA_TIMESLOT_OFFSET:MEDIA_TIMESLOT_OFFSET + 2] = TIMESLOT_2 if ts == 2 else TIMESLOT_1
        p[MEDIA_PAYLOAD_OFFSET:MEDIA_PAYLOAD_OFFSET + MEDIA_PAYLOAD_LEN] = burst_to_payload(burst33)
        p[MEDIA_CALL_TYPE_OFFSET] = CALL_PRIVATE if private else CALL_GROUP
        p[MEDIA_DESTINATION_OFFSET:MEDIA_DESTINATION_OFFSET + 4] = (dst << 8).to_bytes(4, "little")
        p[MEDIA_SOURCE_OFFSET:MEDIA_SOURCE_OFFSET + 4] = (src << 8).to_bytes(4, "little")
        return bytes(p)

    def build_call(self, src, tg, ts, ambe72_frames, private=False, alias=None, gps_lc=None, term=True):
        """The media of a call: voice LC header, bursts A..F, terminator. The bursts are the
        suite's (clients.dmr), with the base station syncs of the capture and this repeater's colour
        code (that of the capture, 1, by default)."""
        dmr = _dmr()
        lc = dmr.voice_lc(src, tg, private)
        pkts = [("head", self.media(SLOT_VOICE_LC_HEADER, ts, src, tg, dmr.data_burst(
            dmr.full_lc(lc, dmr.VOICE_LC_HEADER_CRC_MASK), self.cc, dmr.DT_VOICE_LC_HEADER, dmr.SYNC_BS_DATA),
            private))]
        vtx = dmr.VoiceTx(lc, cc=self.cc, talker_alias=alias, duplex=True, extra_lcs=[gps_lc] if gps_lc else ())
        frames = list(ambe72_frames)
        frames += [frames[-1]] * ((-len(frames)) % 3) if frames else []
        for i in range(0, len(frames), 3):
            n = (i // 3) % 6
            burst = dmr.voice_burst(frames[i:i + 3], vtx.middle(n))
            pkts.append(("voice", self.media(SLOT_VOICE[n], ts, src, tg, burst, private)))
        if term:
            pkts.append(("term", self.media(SLOT_VOICE_LC_TERMINATOR, ts, src, tg, dmr.data_burst(
                dmr.full_lc(lc, dmr.TERMINATOR_WITH_LC_CRC_MASK), self.cc, dmr.DT_TERMINATOR_WITH_LC, dmr.SYNC_BS_DATA),
                private)))
        return pkts

    def send_call(self, src, tg, ts, ambe72_frames, private=False, alias=None, gps_lc=None, term=True,
                  start_event=None):
        """A call in real time, a packet every 60 ms. term False: no terminator (the repeater
        stops sending)."""
        # in one go: a jump of the wire sequence within a call is a new call for the master
        with self.tx_lock:
            pkts = self.build_call(src, tg, ts, ambe72_frames, private, alias, gps_lc, term)
        if start_event is not None:
            start_event.wait()
        self._paced([p for _, p in pkts])
        return {"packets": len(pkts), "frames": len(ambe72_frames)}

    def _paced(self, bodies):
        nxt = time.monotonic()
        for b in bodies:
            d = nxt - time.monotonic()
            if d > 0:
                time.sleep(d)
            nxt += SLOT_INTERVAL
            self._media_out(b)

    def send_raw(self, lines):
        """Packets as they are (bytes or hex lines), one every 60 ms, on the media path."""
        self._paced([bytes.fromhex(x) if isinstance(x, str) else bytes(x) for x in lines])

    def send_data(self, src, dst, ts, bursts, private=True):
        """A message to a radio or a group [(data type, 33 byte burst)], a packet every 60 ms, each on the line of the
        captured SMS (sms_private_hello_ts1.hex, the rate 3/4 block sms_private_pd685g_34_ts2.hex) for its slot type."""
        dmr = _dmr()
        lines = {p[18:20]: p for p in load_hex("sms_private_hello_ts1.hex") + load_hex("sms_private_pd685g_34_ts2.hex")}
        out = []
        for dt, burst in bursts:
            p = bytearray(lines[SLOT_DATA[dt].to_bytes(2, "big")])
            self.seq = (self.seq + 1) & 0xFFFFFFFF
            p[MEDIA_SEQUENCE_OFFSET:MEDIA_SEQUENCE_OFFSET + 4] = self.seq.to_bytes(4, "little")
            p[MEDIA_ROUTING_TS_OFFSET] = ts
            p[MEDIA_TIMESLOT_OFFSET:MEDIA_TIMESLOT_OFFSET + 2] = TIMESLOT_2 if ts == 2 else TIMESLOT_1
            bits = dmr.to_bits(burst)
            p[MEDIA_PAYLOAD_OFFSET:MEDIA_PAYLOAD_OFFSET + MEDIA_PAYLOAD_LEN] = burst_to_payload(
                dmr.slot_burst(bits[:98] + bits[166:], dt, self.cc, dmr.SYNC_BS_DATA))
            p[MEDIA_CALL_TYPE_OFFSET] = CALL_PRIVATE if private else CALL_GROUP
            p[MEDIA_DESTINATION_OFFSET:MEDIA_DESTINATION_OFFSET + 4] = (dst << 8).to_bytes(4, "little")
            p[MEDIA_SOURCE_OFFSET:MEDIA_SOURCE_OFFSET + 4] = (src << 8).to_bytes(4, "little")
            out.append(bytes(p))
        self._paced(out)

    def data_packets(self, ts):
        """The data the master sent on this slot, as MMDVMClient.data_packets has it: the burst on
        colour code 1. A message begins with sequence 0."""
        dmr = _dmr()
        out, sid = [], 0
        with self.lock:
            data = list(self.data)
        for t, p in data:
            if p[MEDIA_TIMESLOT_OFFSET:MEDIA_TIMESLOT_OFFSET + 2] != (TIMESLOT_2 if ts == 2 else TIMESLOT_1):
                continue
            seq = int.from_bytes(p[MEDIA_SEQUENCE_OFFSET:MEDIA_SEQUENCE_OFFSET + 4], "little")
            sid += seq == 0
            burst = payload_to_burst(p[MEDIA_PAYLOAD_OFFSET:MEDIA_PAYLOAD_OFFSET + MEDIA_PAYLOAD_LEN])
            bits = dmr.to_bits(burst)
            cc, dt, wrong = dmr.golay2087_decode(bits[98:108] + bits[156:166])
            assert (cc, wrong) == (self.cc, 0) and SLOT_DATA[dt] == int.from_bytes(p[18:20], "big"), p.hex()
            assert p[MEDIA_PACKET_TYPE_OFFSET] == 1 and p[MEDIA_ROUTING_TS_OFFSET] == ts, p.hex()
            src, dst = media_ids(p)
            out.append({"dt": dt, "burst": dmr.slot_burst(bits[:98] + bits[166:], dt), "seq": seq, "src": src, "dst": dst,
                        "private": p[MEDIA_CALL_TYPE_OFFSET] == CALL_PRIVATE, "sid": str(sid), "t": t})
        return out

    # ------------------------------------------------------------ playback
    def replay(self, call):
        """The call's media again, with this repeater's wire sequence (DMRlink GROUP_REPEAT)."""
        bodies = []
        for p in call.raw:
            slot = int.from_bytes(p[MEDIA_SLOT_TYPE_OFFSET:MEDIA_SLOT_TYPE_OFFSET + 2], "big")
            # deviation from DMRlink playback.py: the master's EEEE call start (a stream without header)
            # is not played back; a repeater sends none
            if slot in (SLOT_HYTERA_SYNC, SLOT_WAKEUP):
                continue
            # deviation from DMRlink playback.py, which replays the packets as they came: the wire
            # sequence is this repeater's own, so the master does not take the replay for duplicates
            b = bytearray(p)
            self.seq = (self.seq + 1) & 0xFFFFFFFF
            b[MEDIA_SEQUENCE_OFFSET:MEDIA_SEQUENCE_OFFSET + 4] = self.seq.to_bytes(4, "little")
            bodies.append(bytes(b))
        self._paced(bodies)


def playback_main(args):
    def log(text):
        print(time.strftime("%H:%M:%S"), text, flush=True)

    r = HyteraRepeater(args.master, args.port, args.id, args.callsign, decode=False, log=log)
    pending = queue.Queue()

    def on_call(c):
        if c.ts == PLAYBACK_TS and c.dst == PLAYBACK_TG and not c.private:
            pending.put((time.monotonic(), c))

    r.on_call = on_call
    while not r.start():
        log("no answer from the master, registering again")
        r.close()
        time.sleep(2)
    while True:
        t, c = pending.get()
        d = t + PLAYBACK_PAUSE - time.monotonic()
        if d > 0:
            time.sleep(d)
        log(f"Playing back transmission from subscriber: {c.src} to {c.dst} TS{c.ts}, {len(c.raw)} packets")
        r.replay(c)
        log(f"Playback done: {c.src}")


def main(argv=None):
    ap = argparse.ArgumentParser(description="A Hytera repeater for urfd's Hytera master")
    ap.add_argument("--playback", action="store_true", help="replay group calls on TS2 TG 9002")
    ap.add_argument("--master", required=True)
    ap.add_argument("--port", type=int, default=DEFAULT_P2P_PORT)
    ap.add_argument("--id", type=int, default=123458)
    ap.add_argument("--callsign", default="Q0APB")
    args = ap.parse_args(argv)
    if not args.playback:
        ap.error("only --playback runs from the command line")
    playback_main(args)


if __name__ == "__main__":
    sys.exit(main())
