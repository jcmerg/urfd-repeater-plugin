"""A Motorola IPSC repeater (peer) for urfd's IPSC master, for test_ipsc.py.

Port of ipsc2hbp tests/fake_ipsc_peer.py (n0mjs710/ipsc2hbp b85edda, GPLv3 or later),
Copyright (C) 2026 Cortney T. Buffington, N0MJS <n0mjs@me.com>

What it keeps from there: MASTER_REG_REQ / MASTER_ALIVE_REQ with the peer's mode byte, flags
and IPSC version, DE_REG_REQ, the HMAC-SHA1 digest (10 bytes) on every packet and its check on
every packet received, the GROUP_VOICE header layout (opcode, peer ID, call seq, source,
destination, call type, call control, call info, RTP header, burst type).

What it adds (fake_ipsc_peer.py sends zeroed bursts and only prints what it receives):
- real voice: the 72 bit DMR AMBE+2 frames of the suite's vocoder as three 49 bit frames per
  burst (19 bytes, at bit 0, 50 and 100), the bursts A to F of a superframe with the layout
  Motorola repeaters send (and the plugin's ipsc/IpscVoice.cpp builds): the control byte, the
  embedded LC fragments of bursts B to E, the LC repeat of burst E; the voice LC header and
  terminator with their RS(12,9) parity; 60 ms pacing and RTP sequence and timestamps;
- a talker alias in the embedded LC of every other superframe (as MMDVMHost sends it), and
  further LCs given there in turn with it (a GPS Info LC);
- private calls (PRIVATE_VOICE);
- data (PRIVATE_DATA, GROUP_DATA), both ways, with the layout that the captures of an XPR 8400 have in
  ipsc2mmdvm ccc0c69 internal/ipsc/rig_capture_test.go (MIT, Copyright (c) 2025-2026 Jacob McSwain);
- a receive thread that collects the calls the master sends (Call: source, destination, slot,
  header, terminator, AMBE frames, arrival times, the talker alias of the embedded LC);
- keep-alives every 5 s from a thread, which a test can stop (a repeater that goes silent);
- a colour code (cc): the slot type byte of its voice header and terminator and the EMB byte of
  its bursts B..F carry it, and each received call notes the colour codes the master sent.

The DMR helpers (bit packing, LC parity, embedded LC, talker alias) are the suite's
(clients.dmr, clients.ambe49).
"""
import hashlib
import hmac
import os
import random
import socket
import struct
import threading
import time
from dataclasses import dataclass, field

from clients import ambe49
from clients.dmr import (DT_RATE_34, EmbeddedCollector, FLCO_GROUP, FLCO_PRIVATE, FLCO_TA_HEADER, bptc_encode, embedded_encode,
                         from_bits, full_lc, parse_data_burst, parse_lc, slot_burst, talker_alias_lcs, talker_alias_text,
                         to_bits, trellis_encode, voice_lc)
from clients.dmr_text import trellis_decode

# opcodes (ipsc/const.py of ipsc2hbp)
GROUP_VOICE = 0x80
PRIVATE_VOICE = 0x81
GROUP_DATA = 0x83
PRIVATE_DATA = 0x84
MASTER_REG_REQ = 0x90
MASTER_REG_REPLY = 0x91
PEER_LIST_REQ = 0x92
PEER_LIST_REPLY = 0x93
MASTER_ALIVE_REQ = 0x96
MASTER_ALIVE_REPLY = 0x97
DE_REG_REQ = 0x9A
DE_REG_REPLY = 0x9B

VOICE_HEAD = 0x01
VOICE_TERM = 0x02
DATA_END = 0x13               # the packet that ends a data call without its last block
SLOT1_VOICE = 0x0A
SLOT2_VOICE = 0x8A

TS_CALL_MSK = 0x20
END_MSK = 0x40
IPSC_VER = b"\x04\x02\x04\x01"
AUTH_DIGEST_LEN = 10

# operational, digital, TS1 and TS2 linked
PEER_MODE = b"\x6A"
# voice and data calls, authentication
PEER_FLAGS = b"\x00\x00\x00\x1C"

# the voice header and terminator: the fixed bytes around the LC (Motorola)
LC_PRE = bytes([0x80, 0x00, 0x0A, 0x80, 0x0A, 0x00, 0x60])
VOICE_LC_HEADER_CRC_MASK = 0x96
TERMINATOR_WITH_LC_CRC_MASK = 0x99
# LCSS of bursts B..F: the EMB byte after the fragment (B..D), after the LC repeat (E) and at the
# end of F is colour code << 4 | PI << 3 | LCSS << 1, the first EMB byte without its parity
EMB_LCSS = [1, 3, 3, 2, 0]


def emb_byte(cc, pos):
    """The IPSC EMB byte of burst pos 1..5 (B..F) on colour code cc, PI 0 (0x12 0x16 0x16 0x14 0x10 on 1)."""
    return (cc << 4) | (EMB_LCSS[pos - 1] << 1)

GV_CTRL_SYNC = 0x40           # control byte: burst A

SLOT_INTERVAL = 0.060
KEEPALIVE_INTERVAL = 5.0


def parse_key(text):
    """AuthKey text -> 20 byte key (hex, filled with zeros on the left), empty: no key."""
    return bytes.fromhex(text.strip().rjust(40, "0")) if text else b""


def pack_ambe19(frames72):
    """3 x 9 byte frames -> the 19 byte IPSC AMBE field (49 bit frames at bit 0, 50, 100)."""
    bits = [0] * 152
    for k, f in enumerate(frames72):
        v = ambe49.ambe72_to_int49(f)
        for i in range(49):
            bits[50 * k + i] = (v >> (48 - i)) & 1
    return from_bits(bits)


def unpack_ambe19(field19):
    """The 19 byte IPSC AMBE field -> 3 x 9 byte 72 bit DMR frames."""
    bits = to_bits(field19)
    out = []
    for k in range(3):
        v = 0
        for i in range(49):
            v = (v << 1) | bits[50 * k + i]
        out.append(ambe49.int49_to_ambe72(v))
    return out


# the 19 byte AMBE field of three silence frames, as the master fills an empty slot
SILENCE19 = pack_ambe19([bytes.fromhex("ACAA402000444080 80".replace(" ", ""))] * 3)


@dataclass
class Call:
    """One call the master sent this peer."""
    src: int = 0
    dst: int = 0
    ts: int = 0
    private: bool = False
    call_seq: int = 0
    head: bool = False            # a VOICE_HEAD came
    heads: int = 0
    term: bool = False            # a VOICE_TERM came
    head_lc: dict = field(default_factory=dict)
    frames: list = field(default_factory=list)      # 72 bit AMBE frames, 3 per burst
    arrivals: list = field(default_factory=list)    # monotonic time of each voice burst
    bursts: list = field(default_factory=list)      # control byte of each voice burst
    t_start: float = 0.0
    t_end: float = 0.0
    talker_alias: str = None
    emb_voice_lcs: list = field(default_factory=list)   # (src, dst) of the embedded voice LCs
    master_id: int = 0
    head_cc: int = None           # colour code of the slot type byte of the voice header
    term_cc: int = None           # and of the terminator
    emb_ccs: set = field(default_factory=set)   # colour codes of the EMB bytes of bursts B..F


class IpscPeer:
    """An IPSC peer (repeater) of urfd's IPSC master:

        p = IpscPeer(host, 56002, 123457, "0123456789ABCDEF")
        p.register()                       # True when the master answered
        p.send_call(1234567, 9001, 1, frames)
        calls = p.calls_received(5.0)
        p.deregister(); p.close()
    """

    def __init__(self, host, port, peer_id, key, local_port=0, keepalive=True, cc=1):
        self.cc = cc                       # the colour code of what this repeater transmits
        self.host, self.port = host, port
        self.addr = (host, port)
        self.peer_id = peer_id
        self.key = parse_key(key) if isinstance(key, str) else (key or b"")
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("0.0.0.0", local_port))
        self.sock.settimeout(0.1)
        self.lock = threading.Lock()
        self.cond = threading.Condition(self.lock)
        self.replies = []                  # (opcode, payload without digest)
        self.calls = []                    # finished and running Calls, oldest first
        self.cur = {}                      # ts -> Call being received
        self.collectors = {}               # ts -> (EmbeddedCollector, ta blocks)
        self.pos = {}                      # ts -> superframe position of the next burst
        self.last_rx = 0.0
        self.raw = []                      # (time, burst type, call seq, RTP seq, RTP timestamp, length) of voice
        self.data = []                     # (time, packet) of private data
        self.bad_digest = 0
        self.unknown = []
        self.master_id = None
        self.registered = False
        self.keepalive = keepalive         # False: no keep-alives (the repeater went silent)
        self.last_ka = 0.0
        self.ka_replies = 0
        self.call_seq = random.randint(1, 255)
        self.rtp_seq = random.randint(0, 0xFFFF)
        self.running = True
        self.thread = threading.Thread(target=self._rx_loop, daemon=True, name=f"ipsc-{peer_id}")
        self.thread.start()

    # ------------------------------------------------------------ packets
    def _sign(self, pkt):
        if not self.key:
            return pkt
        return pkt + hmac.new(self.key, pkt, hashlib.sha1).digest()[:AUTH_DIGEST_LEN]

    def _strip(self, data):
        if not self.key:
            return data
        if len(data) <= AUTH_DIGEST_LEN:
            return None
        payload, digest = data[:-AUTH_DIGEST_LEN], data[-AUTH_DIGEST_LEN:]
        good = hmac.new(self.key, payload, hashlib.sha1).digest()[:AUTH_DIGEST_LEN]
        return payload if hmac.compare_digest(digest, good) else None

    def send(self, pkt, sign=True):
        self.sock.sendto(self._sign(pkt) if sign else pkt, self.addr)

    def _id(self):
        return struct.pack(">I", self.peer_id)

    def _expect(self, opcode, timeout):
        end = time.monotonic() + timeout
        with self.cond:
            while True:
                for i, (op, p) in enumerate(self.replies):
                    if op == opcode:
                        del self.replies[i]
                        return p
                left = end - time.monotonic()
                if left <= 0:
                    return None
                self.cond.wait(left)

    # ------------------------------------------------------------ registration
    def register(self, timeout=3.0):
        """MASTER_REG_REQ, then PEER_LIST_REQ (as a repeater does); True when the master answered."""
        with self.lock:
            self.replies = []
        self.send(bytes([MASTER_REG_REQ]) + self._id() + PEER_MODE + PEER_FLAGS + IPSC_VER)
        r = self._expect(MASTER_REG_REPLY, timeout)
        if r is None:
            return False
        self.master_id = int.from_bytes(r[1:5], "big")
        self.reg_reply = r
        self.send(bytes([PEER_LIST_REQ]) + self._id())
        self.peer_list = self._expect(PEER_LIST_REPLY, timeout)
        self.registered = True
        self.last_ka = time.monotonic()
        return True

    def alive(self, timeout=2.0):
        """MASTER_ALIVE_REQ; True when the master answered."""
        self.send(bytes([MASTER_ALIVE_REQ]) + self._id() + PEER_MODE + PEER_FLAGS + IPSC_VER)
        return self._expect(MASTER_ALIVE_REPLY, timeout) is not None

    def deregister(self, timeout=2.0):
        """DE_REG_REQ; True when the master answered."""
        self.registered = False
        self.send(bytes([DE_REG_REQ]) + self._id())
        return self._expect(DE_REG_REPLY, timeout) is not None

    def close(self):
        self.running = False
        self.thread.join(timeout=2)
        try:
            self.sock.close()
        except OSError:
            pass

    # ------------------------------------------------------------ transmit
    def _header(self, opcode, src, dst, ts, call_info_extra, pt, rtp_ts, private):
        self.rtp_seq = (self.rtp_seq + 1) & 0xFFFF
        call_info = (TS_CALL_MSK if ts == 2 else 0) | call_info_extra
        return (bytes([opcode]) + self._id() + bytes([self.call_seq]) + src.to_bytes(3, "big")
                + dst.to_bytes(3, "big") + bytes([0x01 if private else 0x02]) + b"\x00\x00\x43\xE2"
                + bytes([call_info]) + bytes([0x80, pt]) + struct.pack(">HI", self.rtp_seq, rtp_ts)
                + b"\x00\x00\x00\x00")

    def build_call(self, src, tg, ts, ambe_frames, alias=None, private=False, heads=3, term=True, extra_lcs=()):
        """The packets of a call: heads x VOICE_HEAD, the voice bursts, VOICE_TERM. extra_lcs: 9 byte
        LCs (e.g. clients.dmr.gps_info_lc) in the embedded LC of every other superframe, in turn
        with the talker alias blocks."""
        self.call_seq = (self.call_seq % 255) + 1
        opcode = PRIVATE_VOICE if private else GROUP_VOICE
        lc = voice_lc(src, tg, private)
        voice_emb = embedded_encode(lc)
        ta = [embedded_encode(x) for x in talker_alias_lcs(alias)] if alias else []
        ta += [embedded_encode(x) for x in extra_lcs]
        rtp_ts = random.randint(0, 0x7FFFFFFF)
        pkts = []
        head = (bytes([VOICE_HEAD]) + LC_PRE + full_lc(lc, VOICE_LC_HEADER_CRC_MASK)
                + bytes([0x00, (self.cc << 4) | 0x01, 0x00, 0x00]))
        for _ in range(heads):
            pkts.append(("head", self._header(opcode, src, tg, ts, 0, 0xDD, rtp_ts, private) + head))
        frames = list(ambe_frames)
        frames += [frames[-1]] * ((-len(frames)) % 3) if frames else []
        vtype = SLOT2_VOICE if ts == 2 else SLOT1_VOICE
        emb = voice_emb
        for i in range(0, len(frames), 3):
            n = (i // 3) % 6
            sf = i // 18
            if n == 0:
                # the voice LC, or in every other superframe a talker alias block or an extra LC
                # (as MMDVMHost)
                emb = ta[(sf // 2) % len(ta)] if ta and sf % 2 == 1 else voice_emb
            ambe = pack_ambe19(frames[i:i + 3])
            if n == 0:
                body = bytes([vtype, 0x14, GV_CTRL_SYNC]) + ambe
            elif n == 4:
                frag = from_bits(emb[96:128])
                body = bytes([vtype, 0x22, 0x16]) + ambe + frag + lc + bytes([emb_byte(self.cc, n)])
            elif n == 5:
                body = bytes([vtype, 0x19, 0x06]) + ambe + bytes([0, 0, 0, 0, emb_byte(self.cc, n)])
            else:
                frag = from_bits(emb[(n - 1) * 32:n * 32])
                body = bytes([vtype, 0x19, 0x06]) + ambe + frag + bytes([emb_byte(self.cc, n)])
            rtp_ts = (rtp_ts + 480) & 0xFFFFFFFF
            pkts.append(("voice", self._header(opcode, src, tg, ts, 0, 0x5D, rtp_ts, private) + body))
        if term:
            body = (bytes([VOICE_TERM]) + LC_PRE + full_lc(lc, TERMINATOR_WITH_LC_CRC_MASK)
                    + bytes([0x00, (self.cc << 4) | 0x02, 0x00, 0x00]))
            pkts.append(("term", self._header(opcode, src, tg, ts, END_MSK, 0x5E, rtp_ts, private) + body))
        return pkts

    def send_call(self, src, tg, ts, ambe_frames, alias=None, private=False, heads=3, term=True,
                  stop_after=None, start_event=None, extra_lcs=()):
        """A call in real time (a burst every 60 ms). stop_after: the number of voice bursts
        after which the repeater goes silent (no more voice, no terminator)."""
        pkts = self.build_call(src, tg, ts, ambe_frames, alias, private, heads, term, extra_lcs)
        if start_event is not None:
            start_event.wait()
        nxt = time.monotonic()
        sent = 0
        bursts = 0
        for kind, p in pkts:
            if kind == "voice":
                if stop_after is not None and bursts >= stop_after:
                    break
                d = nxt - time.monotonic()
                if d > 0:
                    time.sleep(d)
                nxt += SLOT_INTERVAL
                bursts += 1
            elif kind == "term" and stop_after is not None:
                break
            self.send(p)
            sent += 1
        return {"packets": sent, "bursts": bursts, "frames": len(ambe_frames)}

    def send_data(self, src, dst, ts, bursts, private=True):
        """A message to a radio or a group [(data type, 33 byte burst)], a packet every 60 ms."""
        self.call_seq = (self.call_seq % 255) + 1
        control = random.getrandbits(32).to_bytes(4, "big")
        rtp_ts = random.randint(0, 0x7FFFFFFF)
        nxt = time.monotonic()
        for i, (dt, burst) in enumerate(bursts):
            bits = to_bits(burst)
            if dt == DT_RATE_34:
                block = trellis_decode(bits[:98] + bits[166:])
                block = block[2:] + block[:2]
            else:
                block = parse_data_burst(burst)[0]
            last = i == len(bursts) - 1
            pt = 0x5E | (0x80 if i == 0 else 0) if last else 0xDD if i == 0 else 0x5D
            head = bytearray(self._header(PRIVATE_DATA if private else GROUP_DATA, src, dst, ts, END_MSK if last else 0, pt, rtp_ts, True))
            head[13:17] = control
            rtp_ts = (rtp_ts + 480) & 0xFFFFFFFF
            body = (bytes([dt, 0xC0 if ts == 2 else 0x40]) + struct.pack(">H", (len(block) + 8) // 2) + b"\x80\x0a"
                    + struct.pack(">H", 8 * len(block)) + block + bytes([0x00, self.cc << 4 | dt, 0x76, 0x46]))
            time.sleep(max(0, nxt - time.monotonic()))
            nxt += SLOT_INTERVAL
            self.send(bytes(head) + body)

    # ------------------------------------------------------------ receive
    def data_packets(self, ts):
        """The data the master sent on this slot, as MMDVMClient.data_packets has it: the
        packet's block as a burst on colour code 1."""
        out, first = [], {}
        with self.lock:
            data = list(self.data)
        for t, p in data:
            if (2 if p[17] & TS_CALL_MSK else 1) != ts or p[30] == DATA_END:
                continue
            dt, size = p[30], 18 if p[30] == DT_RATE_34 else 12
            control, rtp = p[13:17].hex(), int.from_bytes(p[20:22], "big")
            new = control not in first
            first.setdefault(control, rtp)
            assert p[12] == 1 and p[18] == 0x80 and p[19] in ((0xDD, 0xDE) if new else (0x5D, 0x5E)), p.hex()
            assert (p[17] & END_MSK != 0) == (p[19] & 0x7F == 0x5E), p.hex()
            assert p[31:38] == (bytes([0xC0 if ts == 2 else 0x40]) + struct.pack(">H", (size + 8) // 2) + b"\x80\x0a"
                                + struct.pack(">H", 8 * size)) and len(p) == 42 + size, p.hex()
            assert p[38 + size + 1] == self.cc << 4 | dt, p.hex()
            block = p[38:38 + size]
            info = trellis_encode(block[16:] + block[:16]) if dt == DT_RATE_34 else bptc_encode(block)
            out.append({"dt": dt, "burst": slot_burst(info, dt), "seq": (rtp - first[control]) & 0xFFFF,
                        "src": int.from_bytes(p[6:9], "big"), "dst": int.from_bytes(p[9:12], "big"), "private": p[0] == PRIVATE_DATA,
                        "sid": control, "t": t})
        return out

    def calls_received(self, timeout=10.0, quiet=1.5):
        """The calls received since the last call of this, once nothing arrived for `quiet`
        seconds after the last of them ended (or `timeout` passed); clears the list."""
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            with self.lock:
                busy = any(c is not None for c in self.cur.values())
                last = self.last_rx
                have = bool(self.calls) or busy
            now = time.monotonic()
            if have and now - last >= quiet + (1.0 if busy else 0.0):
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

    def _rx_loop(self):
        while self.running:
            try:
                data, addr = self.sock.recvfrom(4096)
            except socket.timeout:
                self._tick()
                continue
            except OSError:
                break
            p = self._strip(data)
            if p is None or not p:
                with self.lock:
                    self.bad_digest += 1
                continue
            op = p[0]
            try:
                if op in (GROUP_VOICE, PRIVATE_VOICE):
                    self._voice(p, op == PRIVATE_VOICE)
                elif op in (GROUP_DATA, PRIVATE_DATA) and len(p) >= 31:
                    with self.lock:
                        self.data.append((time.monotonic(), p))
                elif op in (MASTER_REG_REPLY, PEER_LIST_REPLY, MASTER_ALIVE_REPLY, DE_REG_REPLY):
                    with self.cond:
                        if op == MASTER_ALIVE_REPLY:
                            self.ka_replies += 1
                        self.replies.append((op, p))
                        self.cond.notify_all()
                else:
                    with self.lock:
                        self.unknown.append(p[:8].hex())
            except Exception as e:     # keep the thread alive, note it
                with self.lock:
                    self.unknown.append(f"error {e!r}")
            self._tick()

    def _tick(self):
        if self.keepalive and self.registered and time.monotonic() - self.last_ka >= KEEPALIVE_INTERVAL:
            self.last_ka = time.monotonic()
            try:
                self.send(bytes([MASTER_ALIVE_REQ]) + self._id() + PEER_MODE + PEER_FLAGS + IPSC_VER)
            except OSError:
                pass

    def _voice(self, p, private):
        if len(p) < 31:
            return
        now = time.monotonic()
        call_seq = p[5]
        src = int.from_bytes(p[6:9], "big")
        dst = int.from_bytes(p[9:12], "big")
        call_info = p[17]
        btype = p[30]
        with self.lock:
            self.last_rx = now
            self.raw.append((round(now, 4), btype, call_seq, int.from_bytes(p[20:22], "big"),
                             int.from_bytes(p[22:26], "big"), len(p), len(p) >= 52 and p[33:52] == SILENCE19))
            if btype in (VOICE_HEAD, VOICE_TERM):
                ts = 2 if call_info & TS_CALL_MSK else 1
            else:
                ts = 2 if btype & 0x80 else 1
            c = self.cur.get(ts)
            if btype == VOICE_HEAD:
                if c is not None and c.call_seq == call_seq and c.head and not c.frames:
                    c.heads += 1
                    return
                if c is not None:
                    self.calls.append(c)
                lc = parse_lc(p[38:47]) if len(p) >= 50 else {}
                c = Call(src=src, dst=dst, ts=ts, private=private, call_seq=call_seq, head=True, heads=1,
                         head_lc=lc, t_start=now, t_end=now, master_id=int.from_bytes(p[1:5], "big"))
                if len(p) >= 54:
                    c.head_cc = p[51] >> 4
                self.cur[ts] = c
                self.collectors[ts] = (EmbeddedCollector(), {})
                self.pos[ts] = 0
                return
            if btype == VOICE_TERM:
                if c is None:
                    c = Call(src=src, dst=dst, ts=ts, private=private, call_seq=call_seq, t_start=now,
                             master_id=int.from_bytes(p[1:5], "big"))
                c.term = True
                c.t_end = now
                if len(p) >= 54:
                    c.term_cc = p[51] >> 4
                self.calls.append(c)
                self.cur[ts] = None
                return
            if btype not in (SLOT1_VOICE, SLOT2_VOICE) or len(p) < 52:
                self.unknown.append(f"burst {btype:#x} len {len(p)}")
                return
            if c is None or c.call_seq != call_seq:
                if c is not None:
                    self.calls.append(c)
                c = Call(src=src, dst=dst, ts=ts, private=private, call_seq=call_seq, t_start=now,
                         master_id=int.from_bytes(p[1:5], "big"))
                self.cur[ts] = c
                self.collectors[ts] = (EmbeddedCollector(), {})
                self.pos[ts] = 0
            ctrl = p[32]
            if ctrl & GV_CTRL_SYNC:
                self.pos[ts] = 0
            n = self.pos.get(ts, 0) % 6
            self.pos[ts] = n + 1
            c.frames += unpack_ambe19(p[33:52])
            c.arrivals.append(now)
            c.bursts.append(ctrl)
            c.t_end = now
            if n >= 1 and p[31] in (0x19, 0x22) and 31 + p[31] < len(p):
                c.emb_ccs.add(p[31 + p[31]] >> 4)
            if 1 <= n <= 4 and len(p) >= 56:
                coll, ta = self.collectors[ts]
                lcss = 1 if n == 1 else (2 if n == 4 else 3)
                lc = coll.push(lcss, to_bits(p[52:56]))
                if lc is not None:
                    flco = lc[0] & 0x3F
                    if flco in (FLCO_GROUP, FLCO_PRIVATE):
                        x = parse_lc(lc)
                        c.emb_voice_lcs.append((x["src"], x["dst"]))
                    elif FLCO_TA_HEADER <= flco <= FLCO_TA_HEADER + 3:
                        ta[flco - FLCO_TA_HEADER] = lc
                        text, complete = talker_alias_text(ta)
                        if text is not None and complete:
                            c.talker_alias = text


def env_stack():
    return os.environ.get("IPSC_STACK", "ipsc")
