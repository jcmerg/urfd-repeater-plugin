"""What urfd-a shows of a private call or message, for test_ipsc.py and test_hytera.py: its log lines, and
that neither station shows in the last heard list, a WebSocket event or the admin status."""
import asyncio
import json
import re
import threading
import time

from base import Admin, last_heard_list
from clients.dmr import DT_RATE_12, data_message, data_response, load_dmrid, parse_data_burst, slot_burst, to_bits
from clients.dmr_text import Radio, hdap, motorola, read_group, standard, to_group, udp

NAMES = {i: cs for i, (cs, _) in load_dmrid().items()}
PCS = 3     # FLCO of a unit to unit voice call


def who(dmrid):
    """a station in the log"""
    return f"{NAMES[dmrid]} ({dmrid})" if dmrid in NAMES else rf"\S+ \({dmrid}\)"


class Watch(threading.Thread):
    """with Watch(host) as w: ... ; w.check((src, dst, "IPSC", "MMDVM"), ...)"""

    def __init__(self, host):
        super().__init__(daemon=True)
        self.host, self.admin = host, Admin(host)
        self.got = []
        self.ready, self.done = threading.Event(), threading.Event()

    def __enter__(self):
        self.admin.cmd("clear_users")
        self.seq = self.admin.cmd("log", lines=1)["seq"]
        self.start()
        assert self.ready.wait(10), "no WebSocket"
        return self

    def __exit__(self, *a):
        self.done.set()
        self.join(5)

    def run(self):
        asyncio.run(self.listen())

    async def listen(self):
        import websockets
        async with websockets.connect(f"ws://{self.host}:10102", open_timeout=5) as ws:
            self.ready.set()
            while not self.done.is_set():
                try:
                    self.got.append(json.loads(await asyncio.wait_for(ws.recv(), 0.2)))
                except asyncio.TimeoutError:
                    pass
                except websockets.ConnectionClosed:
                    return

    def log(self):
        return self.admin.cmd("log", lines=1000, since=self.seq)["lines"]

    def lines(self):
        """the log lines on private calls and messages, without what stands before them"""
        return [m.group(0) for m in (re.search(r"Private (call|message)\b.*", line) for line in self.log()) if m]

    def hidden(self, stations):
        """the stations show nowhere but in those lines"""
        names = [str(s) for s in stations] + [NAMES[s] for s in stations if s in NAMES]
        def shown(o):
            text = json.dumps(o)
            return any(n in text for n in names)
        lh = last_heard_list(self.host)
        assert not [e for e in lh if shown(e)], lh
        events = [e for e in self.got if str(e.get("event_type", "")).startswith("station")]
        assert not [e for e in events if shown(e.get("payload"))], events
        status = self.admin.cmd("status")
        assert not shown(status), status

    def calls(self, *calls):
        """these calls in this order and no other, each (src, dst, from protocol, to protocol): a line at its
        begin and one at its end"""
        lines = self.lines()
        want = []
        for src, dst, a, b in calls:
            head = rf"Private call P\d+ {a} -> {b} from {self.name_of(src)} to {self.name_of(dst)} "
            want += [head + r"started, (through tcd, level only|transcoded \w+ to \w+)$", head + r"ended after \d+ s$"]
        rest = list(lines)
        for w in want:
            hit = [x for x in rest if re.match(w, x)]
            assert hit, (w, lines)
            rest.remove(hit[0])
        assert not rest, rest
        self.hidden({s for c in calls for s in c[:2]})

    def messages(self, *messages):
        """a line for each of these messages in this order and no other: (src, dst, from protocol, to protocol,
        how it ended). Never what is in it"""
        want = [rf"Private message {a} -> {b} from {self.name_of(src)} to {self.name_of(dst)}{re.escape(end)}$"
                for src, dst, a, b, end in messages]
        lines = self.lines()
        assert len(lines) == len(want) and all(re.match(w, x) for w, x in zip(want, lines)), (want, lines)
        assert not [x for x in self.log() if TEXT in x or TEXT.encode().hex() in x.lower()]
        self.hidden({s for m in messages for s in m[:2]})

    @staticmethod
    def name_of(station):
        """by its ID; a string: an M17 station, by its callsign"""
        if isinstance(station, str):
            return re.escape(station)
        name = who(station)
        return re.escape(name) if station in NAMES else name


def assert_repeater_call(c, src, dst, ts, frames):
    """a whole private call as a repeater gets it (ipsc_peer.Call, hytera_repeater.Call): the vendor's private
    voice, with the stations in the LC of the header and in the embedded LC, in turn with the talker alias"""
    assert c.private and (c.src, c.dst, c.ts) == (src, dst, ts), c
    lc = c.head_lc
    assert (lc["flco"], lc["src"], lc["dst"]) == (PCS, src, dst), lc
    assert c.term and len(c.frames) == frames, (c.term, len(c.frames), frames)
    emb = {tuple(x)[-2:] for x in c.emb_voice_lcs}
    assert emb == {(src, dst)}, c.emb_voice_lcs


def assert_hotspot_call(stream, src, dst, frames, slot=2):
    """a whole private call as a hotspot gets it"""
    m = stream.meta
    assert m["private"] and (m["src_id"], m["dst_id"], m["slot"]) == (src, dst, slot), m
    assert (m["lc_flco"], m["lc_src"], m["lc_dst"]) == (PCS, src, dst), m
    assert stream.ended and len(stream.frames) == frames, (m, len(stream.frames), frames)


# ------------------------------------------------------------------ the same on both kinds of repeater
# rep: the repeater client, ts1/ts2 on modules A and B; name: its protocol in the log. X and Y are radios there

HOTSPOT, HOTSPOT2, GRACE = 1234001, 1234002, 1234007       # the last by M17
X, Y = 1234006, 1234108
HOLD, HANG = 1.9, 5.5
TEXT = "meet at noon"


def heard(rep, *stations):
    """radios (id, slot) key up on the slot's module, without voice: urfd knows where they are"""
    for src, ts in stations:
        rep.clear()
        rep.send_call(src, 9000 + ts, ts, [])
    time.sleep(HOLD)
    rep.clear()


def together(*fns):
    threads = [threading.Thread(target=f) for f in fns]
    for t in threads:
        t.start()
    for t in threads:
        t.join()


def there_and_back(host, rep, name, hotspot, other, frames):
    """X on TS1 calls the hotspot's station, which answers at once; nobody else hears it"""
    with Watch(host) as w:
        for h in (hotspot, other):
            h.start_capture()
        rep.clear()
        rep.send_call(X, HOTSPOT, 1, frames, private=True)
        time.sleep(0.5)
        hotspot.send_frames(frames, tg=X, private=True)
        got = rep.calls_received(timeout=10)
        cap, none = hotspot.stop_capture(), other.stop_capture()
        w.calls((X, HOTSPOT, name, "MMDVM"), (HOTSPOT, X, "MMDVM", name))
    assert_hotspot_call(*cap.streams, X, HOTSPOT, len(frames))
    assert len(got) == 1, got
    assert_repeater_call(got[0], HOTSPOT, X, 1, len(frames))
    assert not none.streams, none.summary()


def both_slots(host, rep, name, hotspot, hotspot2, frames):
    """Two pairs at once: the hotspots' stations call X on TS1 and Y on TS2, and are called back together"""
    heard(rep, (X, 1), (Y, 2))
    with Watch(host) as w:
        together(lambda: hotspot.send_frames(frames, tg=X, private=True),
                 lambda: hotspot2.send_frames(frames, tg=Y, private=True))
        got = {c.ts: c for c in rep.calls_received(timeout=10)}
        for h in (hotspot, hotspot2):
            h.start_capture()
        together(lambda: rep.send_call(X, HOTSPOT, 1, frames, private=True), lambda: rep.send_call(Y, HOTSPOT2, 2, frames, private=True))
        time.sleep(HOLD)
        caps = [h.stop_capture() for h in (hotspot, hotspot2)]
        w.calls((HOTSPOT, X, "MMDVM", name), (HOTSPOT2, Y, "MMDVM", name),
                (X, HOTSPOT, name, "MMDVM"), (Y, HOTSPOT2, name, "MMDVM"))
    assert set(got) == {1, 2}, got
    assert_repeater_call(got[1], HOTSPOT, X, 1, len(frames))
    assert_repeater_call(got[2], HOTSPOT2, Y, 2, len(frames))
    assert_hotspot_call(*caps[0].streams, X, HOTSPOT, len(frames))
    assert_hotspot_call(*caps[1].streams, Y, HOTSPOT2, len(frames))


def across_slots(host, rep, name, frames):
    """X on TS1 calls Y, who was heard on TS2 of the same repeater, and Y answers"""
    time.sleep(HANG)    # the slots are free of calls of a test before this
    heard(rep, (X, 1), (Y, 2))
    with Watch(host) as w:
        rep.send_call(X, Y, 1, frames, private=True)
        time.sleep(0.5)
        rep.send_call(Y, X, 2, frames, private=True)
        got = rep.calls_received(timeout=10)
        w.calls((X, Y, name, name), (Y, X, name, name))
    assert len(got) == 2, got
    assert_repeater_call(got[0], X, Y, 2, len(frames))
    assert_repeater_call(got[1], Y, X, 1, len(frames))


def refused(host, rep, name, hotspot, hotspot2, frames):
    """One line each and nothing on the air: a station nobody knows, the repeater's own ID, a slot that has a
    group call, which goes on"""
    heard(rep, (X, 1))
    with Watch(host) as w:
        hotspot.start_capture()
        for dst in (7654321, rep.peer_id if hasattr(rep, "peer_id") else rep.repeater_id):
            rep.send_call(X, dst, 1, frames[:9], private=True)
            hotspot.send_frames(frames[:9], tg=dst, private=True)
        time.sleep(1.0)
        assert not rep.calls_received(timeout=1.0)
        assert not hotspot.stop_capture().streams
        lines = w.lines()
        assert len(lines) == 4 and all("dropped: not reachable" in x for x in lines), lines
    time.sleep(HOLD)
    with Watch(host) as w:
        # on TG 9001, the module of TS1
        t = threading.Thread(target=lambda: hotspot2.send_frames(frames, tg=9001))
        t.start()
        time.sleep(1.0)
        hotspot.send_frames(frames[:9], tg=X, private=True)
        t.join()
        got = rep.calls_received(timeout=10)
        lines = w.lines()
    assert len(lines) == 1 and re.search(r"MMDVM -> " + name + r" .* dropped: .*busy", lines[0]), lines
    assert [(c.private, c.src, c.dst, len(c.frames)) for c in got] == [(False, HOTSPOT2, 9001, len(frames))], got
    time.sleep(HANG)


def with_m17(host, rep, name, frames, pcm):
    """X calls an M17 station by its DMR ID, which calls X back by callsign"""
    from clients.m17 import M17Client
    heard(rep, (X, 1))
    grace = M17Client(host, callsign=NAMES[GRACE], module="A")
    grace.connect()
    try:
        time.sleep(0.5)
        with Watch(host) as w:
            grace.start_capture()
            rep.send_call(X, GRACE, 1, frames, private=True)
            grace.wait_quiet(1.0, timeout=10)
            streams = grace.stop_capture().streams
            grace.send_pcm(pcm, dst=NAMES[X])
            got = rep.calls_received(timeout=10)
            w.calls((X, NAMES[GRACE], name, "M17"), (NAMES[GRACE], X, "M17", name))
    finally:
        grace.disconnect()
    assert len(streams) == 1 and (streams[0].src, streams[0].dst) == (NAMES[X], NAMES[GRACE]) and streams[0].ended, streams
    assert len(got) == 1, got
    assert_repeater_call(got[0], GRACE, X, 1, len(got[0].frames))
    assert abs(len(got[0].frames) - len(frames)) <= 6, (len(got[0].frames), len(frames))


def switched_off(host, rep, reload, hotspot, frames, dropped):
    """[Private] Enable = false: as without private calls, no line and nothing on the air; a call to a TG
    still links its module (Dial-a-TG). dropped: the Debug line of a data burst"""
    heard(rep, (X, 1))
    assert reload("[Private]\nEnable = false\n"), "urfd-a was not reloaded"
    try:
        time.sleep(1.0)
        with Watch(host) as w:
            hotspot.start_capture()
            rep.send_call(X, HOTSPOT, 1, frames, private=True)
            hotspot.send_frames(frames, tg=X, private=True)
            time.sleep(1.0)
            cap, got = hotspot.stop_capture(), rep.calls_received(timeout=1.0)
            assert not cap.streams and not got, (cap.summary(), got)
            assert not w.lines(), w.lines()
            # a message neither: dropped as all data
            hotspot.start_capture()
            rep.send_data(X, HOTSPOT, 1, message(X, HOTSPOT))
            hotspot.send_data(X, message(HOTSPOT, X))
            time.sleep(1.0)
            hotspot.stop_capture()
            assert not hotspot.data_packets() and not rep.data_packets(1) and not w.lines(), w.lines()
            assert len([x for x in w.log() if dropped in x]) == len(message(X, HOTSPOT)), w.log()
            rep.send_call(X, 9003, 2, [], private=True)
            time.sleep(HOLD)
            assert [x for x in w.log() if "TS2" in x and "module C (TG9003)" in x], w.log()
            rep.send_call(X, 4000, 2, [], private=True)
            time.sleep(HOLD)
    finally:
        assert reload("[Private]\nEnable = true\n"), "urfd-a was not reloaded"
        time.sleep(1.0)


def cut_when_gone(host, rep, name, hotspot, frames, leave):
    """The repeater leaves (leave()) while X talks to the hotspot: the call is cut and ends, the hotspot gets its end"""
    heard(rep, (X, 1))
    with Watch(host) as w:
        hotspot.start_capture()
        t = threading.Thread(target=lambda: rep.send_call(X, HOTSPOT, 1, frames, private=True))
        t.start()
        time.sleep(1.5)
        leave()
        t.join()
        time.sleep(1.0)
        streams = hotspot.stop_capture().streams
        lines = w.lines()
    want = ("started, through tcd, level only", "cut: the repeater is gone", "ended after 1 s")
    assert len(lines) == 3 and all(x.endswith(e) for x, e in zip(lines, want)), lines
    assert len(streams) == 1 and streams[0].ended and 0 < len(streams[0].frames) < len(frames), streams


# ------------------------------------------------------------------ private messages

def message(src, dst, blocks=4, rate="1/2", **kw):
    size = {"1/2": 12, "3/4": 18, "1": 24}[rate]
    return data_message(src, dst, TEXT.encode().ljust(size * blocks - 4), rate, **kw)


def assert_message(packets, src, dst, sent, paced=False):
    """one message, these bursts and no other: what is in them, a repeater has another sync and colour code"""
    def plain(p):
        bits = to_bits(p["burst"])
        return p["dt"], slot_burst(bits[:98] + bits[166:], p["dt"])
    assert [plain(p) for p in packets] == sent, [(p["dt"], p["burst"].hex()) for p in packets]
    assert {(p["src"], p["dst"], p["private"]) for p in packets} == {(src, dst, True)}, packets
    assert [p["seq"] for p in packets] == list(range(len(sent))) and len({p["sid"] for p in packets}) == 1, packets
    if paced:
        gaps = [b["t"] - a["t"] for a, b in zip(packets, packets[1:])]
        assert all(0.03 < g < 0.1 for g in gaps) and sum(gaps) > 0.055 * len(gaps), gaps


def messages(host, rep, name, hotspot, other):
    """X on TS1 writes to the hotspot's station, whose radio answers with its response, and gets a message back.
    A hotspot has the first preamble, a repeater every one. Then a call goes there: the slot is free again"""
    with Watch(host) as w:
        for h in (hotspot, other):
            h.start_capture()
        rep.clear()
        there, answer, back = message(X, HOTSPOT), data_response(HOTSPOT, X), message(HOTSPOT, X, 5, "3/4")
        rep.send_data(X, HOTSPOT, 1, there)
        time.sleep(0.3)
        assert_message(hotspot.data_packets(), X, HOTSPOT, there[:1] + there[3:])
        hotspot.send_data(X, answer)
        time.sleep(0.5)
        assert_message(rep.data_packets(1), HOTSPOT, X, answer)
        time.sleep(HOLD)
        rep.clear()
        hotspot.send_data(X, back)
        time.sleep(HOLD + 0.5)
        assert_message(rep.data_packets(1), HOTSPOT, X, back, paced=True)
        assert not rep.data_packets(2)
        for h in (hotspot, other):
            h.stop_capture()
        assert not other.data_packets(1) and not other.data_packets(2)
        w.messages((X, HOTSPOT, name, "MMDVM", ", data, 4 blocks, delivered"), (HOTSPOT, X, "MMDVM", name, ", data, 5 blocks, delivered"))


def group_texts(host, rep, name, hotspot, other, *more):
    """A text to a talkgroup from the repeater and one from a hotspot reach whoever else is on the module, on its
    own slot and talkgroup; other data to a talkgroup goes nowhere. hotspot is on module A (the repeater's TS1),
    other on none of the repeater's; more: repeaters of any kind with TS1=9001"""
    stations = [hotspot, other, rep, *more]

    def clear():
        time.sleep(HANG + 0.5)      # the slots are free
        for s in stations:
            s.raw_rx = s.data = []

    def packets(s):
        return {ts: s.data_packets(ts) for ts in (1, 2)}

    def assert_got(src, port, *receivers):
        """each (station, slot, talkgroup) has the text, and nobody else anything"""
        end = time.monotonic() + 10
        while receivers and time.monotonic() < end and not all(packets(s)[ts] for s, ts, _ in receivers):
            time.sleep(0.2)
        time.sleep(1.5)
        for s, ts, tg in receivers:
            got = packets(s)
            assert read_group(got[ts]) == {"src": src, "tg": tg, "port": port, "text": TEXT}
            assert not got[3 - ts], got
        for s in stations:
            assert any(s is r[0] for r in receivers) or packets(s) == {1: [], 2: []}, packets(s)

    with Watch(host) as w:
        for h in (hotspot, other):
            h.start_capture()
        for port in (4007, 5016):
            clear()
            rep.send_data(X, 9001, 1, to_group(X, 9001, TEXT, port), private=False)
            assert_got(X, port, (hotspot, 2, hotspot.tg), *((m, 1, 9001) for m in more))
            clear()
            hotspot.send_data(hotspot.tg, to_group(HOTSPOT, hotspot.tg, TEXT, port), private=False)
            assert_got(HOTSPOT, port, *((r, 1, 9001) for r in (rep, *more)))
        # Hytera's own format stays that: opcode B1, a text to a group
        clear()
        text = TEXT.encode("utf-16-le")
        rep.send_data(X, 9001, 1, data_message(X, 9001, udp(X, 9001, 4200, hdap(0xB1, X, 9001, 1, text), 4100, net=225, snet=10), group=True), private=False)
        time.sleep(3.0)
        for s, ts in ((hotspot, 2), *((m, 1) for m in more)):
            user = b"".join(parse_data_burst(g["burst"])[0] for g in s.data_packets(ts) if g["dt"] == DT_RATE_12)[28:]
            assert (user[0], user[2], user[17:17 + len(text)]) == (9, 0xB1, text), user.hex()
        assert packets(rep) == {1: [], 2: []}
        # the other timeslot, module B
        clear()
        rep.send_data(X, 9002, 2, to_group(X, 9002, TEXT), private=False)
        assert_got(X, 4007, *((m, 2, 9002) for m in more))
        clear()
        rep.send_data(X, 9001, 1, data_message(X, 9001, udp(X, 9001, 4001, b"\x0d\0" + TEXT.encode(), net=225, snet=12), group=True), private=False)
        assert_got(X, 4001)
        for h in (hotspot, other):
            h.stop_capture()
        log = w.log()
    lines = [x for x in log if "Group message" in x]
    assert [x.rsplit(" ", 1)[-1] for x in lines] == ["taken"] * 6 + ["text"] and "not a text" in lines[-1], lines
    assert [name in x for x in lines] == [True, False, True, False, True, True, True], lines
    assert not [x for x in log if TEXT in x or "did not reach" in x], log


def configured_callsign(reload, section, rid, row, log):
    """Callsign<id> with a reload: it comes before every other callsign, one that urfd does not take is refused, and
    without the line the repeater has its former one again. All in one session. row(): the repeater's line of the
    admin socket; log(): urfd-a's log"""
    before, since = row()["callsign"], row()["since"]

    def line(value):
        assert reload(f"[{section}]\nCallsign{rid} = {value}\n"), "urfd-a was not reloaded"
        time.sleep(1.0)
        r = row()
        assert abs(r["since"] - since) <= 1, r
        return r["callsign"]
    try:
        assert line("q0apd") == "Q0APD" != before
        n = len(log().splitlines())
        assert line("N0CALL") == "Q0APD"
        assert [x for x in log().splitlines()[n:] if f"[{section}] Callsign{rid}: N0CALL is no callsign" in x]
    finally:
        after = line("-")
    assert after == before


def messages_both_slots(host, rep, name, hotspot, hotspot2):
    """Two radios of the repeater get a message at once, X on TS1 and Y on TS2; then Y writes to X, who is on the
    other slot, and a rate that a repeater does not take is refused with its line"""
    heard(rep, (X, 1), (Y, 2))
    with Watch(host) as w:
        a, b = message(HOTSPOT, X, 12), message(HOTSPOT2, Y, 8, "3/4")
        together(lambda: hotspot.send_data(X, a), lambda: hotspot2.send_data(Y, b))
        time.sleep(HOLD)
        assert_message(rep.data_packets(1), HOTSPOT, X, a, paced=True)
        assert_message(rep.data_packets(2), HOTSPOT2, Y, b, paced=True)
        lines = w.lines()
        assert len(lines) == 2 and all(re.search(r", data, (12|8) blocks, delivered$", x) for x in lines), lines
    time.sleep(HANG)
    rep.clear()
    with Watch(host) as w:
        c = message(Y, X, 6)
        rep.send_data(Y, X, 2, c)
        time.sleep(HOLD)
        assert_message(rep.data_packets(1), Y, X, c, paced=True)
        w.messages((Y, X, name, name, ", data, 6 blocks, delivered"))
    time.sleep(HANG)
    with Watch(host) as w:
        hotspot.send_data(X, message(HOTSPOT, X, 3, "1"))
        time.sleep(HOLD)
        lines = w.lines()
        assert len(lines) == 1 and lines[0].endswith("dropped: a data rate that the repeater does not take"), lines


def message_then_call(host, rep, name, hotspot, frames):
    """A message and then a call to the same radio: the slot is given back, the call is whole. And a message right
    after a call of the same pair, which an IPSC repeater gets once its hang time is over"""
    heard(rep, (X, 1))
    time.sleep(HANG)
    rep.clear()
    sent = message(HOTSPOT, X)
    hotspot.send_data(X, sent)
    time.sleep(0.2)
    hotspot.send_frames(frames, tg=X, private=True)
    got = rep.calls_received(timeout=10)
    assert len(got) == 1, got
    assert_repeater_call(got[0], HOTSPOT, X, 1, len(frames))
    hotspot.send_frames(frames, tg=X, private=True)
    time.sleep(0.2)
    rep.clear()
    hotspot.send_data(X, sent)
    time.sleep(3.5)
    assert_message(rep.data_packets(1), HOTSPOT, X, sent, paced=True)
    time.sleep(HANG)


def message_waits(host, rep, name, hotspot, frames, leave):
    """At a repeater that takes no data right after voice a message waits, longer than its source is awaited. Its one
    line says what became of it: a call drops it; one goes out and the call drops the next, which waits behind it;
    the repeater leaves (leave())"""
    sent = message(HOTSPOT, X)
    dropped = ", 4 blocks, dropped: "

    def after_a_call(cut, *ends, first=1.9):
        heard(rep, (X, 1))
        time.sleep(HANG)
        hotspot.send_frames(frames[:18], tg=X, private=True)
        time.sleep(0.2)
        rep.clear()
        with Watch(host) as w:
            hotspot.send_data(X, sent)
            time.sleep(first)
            assert not w.lines(), w.lines()     # no end yet
            cut()
            time.sleep(1.0)
            lines = [x for x in w.lines() if x.startswith("Private message")]
            assert len(lines) == len(ends) and all(x.endswith(e) for x, e in zip(lines, ends)), (lines, ends)
            assert all(re.match(rf"Private message MMDVM -> {name} from {w.name_of(HOTSPOT)} to {w.name_of(X)}[ ,]", x)
                       for x in lines), lines
            time.sleep(HOLD)
            assert [x for x in w.lines() if x.startswith("Private message")] == lines, w.lines()

    def call():
        hotspot.send_frames(frames[:18], tg=X, private=True)

    def another_and_a_call():
        hotspot.send_data(X, sent)
        time.sleep(0.8)
        assert_message(rep.data_packets(1), HOTSPOT, X, sent, paced=True)
        call()

    after_a_call(call, dropped + "voice on its timeslot")
    assert len(rep.data_packets(1)) < len(sent), rep.data_packets(1)
    # the second one is dropped while its source is still awaited, so before it has its length
    after_a_call(another_and_a_call, ", 4 blocks, delivered", "dropped: voice on its timeslot", first=1.7)
    after_a_call(leave, dropped + "the repeater is gone")


class RadioAt:
    """A radio at a repeater, for clients.dmr_text.Radio"""

    def __init__(self, rep, dmrid):
        self.rep, self.dmrid = rep, dmrid

    def data_packets(self, slot):
        return self.rep.data_packets(slot)

    def send_data(self, dst, bursts, slot, src=None):
        self.rep.send_data(src or self.dmrid, dst, slot, bursts)


def texts_with_m17(host, rep, name):
    """X writes to an M17 station and gets the response, in the DMR standard's format and in Motorola's; the answer
    of the M17 station reaches X, who confirms it"""
    from clients.m17 import M17Client
    heard(rep, (X, 1))
    grace = M17Client(host, callsign=NAMES[GRACE], module="A")
    grace.connect()
    try:
        time.sleep(0.5)
        with Watch(host) as w:
            radio = Radio(RadioAt(rep, X), GRACE, 1)
            for text, fmt in ((TEXT, standard), (TEXT + " too", motorola)):
                radio.write(text, fmt, preambles=3)
                p = radio.wait()
                assert p and p["response"] == 0x08 and p["ns"] == (radio.ns - 1) % 8, p
            ack = radio.wait()
            assert ack and ack.get("tms_ack") and ack["number"] == 1, ack
            radio.respond(ack)
            assert [p[p.index(TEXT.encode()):-3].decode() for _, p in grace.packets] == [TEXT, TEXT + " too"], grace.packets
            time.sleep(HANG)
            grace.send_packet(TEXT.encode() + b"\0", dst=NAMES[X])
            p = radio.wait()
            assert p and p["text"] == TEXT, p
            assert min(p["gaps"]) > 0.03 and max(p["gaps"]) < 0.15, p["gaps"]
            radio.respond(p)
            time.sleep(1.0)
            n = f", {len(TEXT)} characters, delivered"
            w.messages((X, NAMES[GRACE], name, "M17", n),
                       (X, NAMES[GRACE], name, "M17", n.replace(str(len(TEXT)), str(len(TEXT) + 4))),
                       (NAMES[GRACE], X, "M17", name, n + ", the radio confirmed it"))
    finally:
        grace.disconnect()


# ------------------------------------------------------------------ programs of the operator, [APRS] and [Access]

SERVICE, TOKEN = 9990100, "e2e-repeater-0123456789"
SERVICES = f"""[Service.texts]
Token = {TOKEN}
Allow = text
Numbers = {SERVICE}
"""


def services_and_positions(host, rep, name, reload):
    """X writes to a program and gets its answer, each confirmed. Then the radio registers at the number of [APRS],
    is asked for its position and sends it: it is on APRS-IS, and a text gets the settings"""
    import socket
    import sys
    sys.path += ["/e2e/tools", "/e2e/tests"]
    from clients.service import ServiceClient
    from fake_aprsis import FakeAprsIs
    from test_aprs import ACK, NUMBER, PLACE_APRS, REGISTER, DataRadio, report, start_request
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect((host, 9))
        here = s.getsockname()[0]
    heard(rep, (X, 1))
    aprsis = FakeAprsIs().start()
    try:
        assert reload(SERVICES + f"[APRS]\nEnable = true\nCallsign = N0CALL-10\nPasscode = 13023\nServer = {here}:14580\n"
                      f"Modules = A\nPrecisionA = 0\nNumbers = {NUMBER}\n"), "urfd-a was not reloaded"
        assert aprsis.wait_for(lambda l: l.startswith("user "), 10)
        with ServiceClient(host, "texts", TOKEN) as s, Watch(host) as w:
            radio = Radio(RadioAt(rep, X), SERVICE, 1)
            radio.write(TEXT, motorola, preambles=3)
            m = s.wait("text")
            assert m and (m["text"], m["to"], m["from"]["id"], m["from"]["via"], m["from"]["auth"]) == (TEXT, SERVICE, X, name, "none"), m
            p = radio.wait()
            assert p and p["response"] == ACK, p
            ack = radio.wait()
            assert ack and ack.get("tms_ack"), ack
            radio.respond(ack)
            s.send({"type": "send_text", "ref": 1, "from": SERVICE, "to": X, "text": "yes"})
            p = radio.wait(15)
            assert p and p["text"].strip() == "yes", p
            radio.respond(p)
            radio.ack_text(p)
            r = s.wait("text_result", 15, ref=1)
            assert r and r["result"] == "confirmed", r
            time.sleep(HANG)
            rep.clear()
            data = DataRadio(RadioAt(rep, X))
            data.slot = 1
            assert data.data(4005, REGISTER) == ACK
            data.expects((4005, bytes.fromhex("0002bf01")), (4001, start_request(300)))
            mark = len(aprsis.lines())
            assert data.data(4001, report()) == ACK
            line = aprsis.wait_for(lambda l: PLACE_APRS in l, 5, mark)
            assert line and line.startswith(NAMES[X]), aprsis.lines()
            data.write("APRS", motorola, preambles=3)
            data.serve(lambda: data.heard)
            assert data.heard and data.heard[0][1].startswith("APRS on, every 5 min"), data.heard
            w.hidden({X})
    finally:
        reload("[APRS]\nEnable = false\n")
        aprsis.stop()
        time.sleep(HANG)


def access(host, rep, reload, hotspot, other, frames):
    """[Access] listen = no for the repeater on module A, a static TG: it hears nothing of A and still B, and its
    radios do not get onto A. talk = no for a radio: only the others talk. Without the rules all of it is as before"""
    def reaches(what):
        """(TG9001 to the repeater, TG9002 to it, X on TS1 to the hotspot, Y on TS1 to it)"""
        time.sleep(HOLD)
        rep.clear()
        together(lambda: hotspot.send_frames(frames, tg=9001), lambda: other.send_frames(frames, tg=9002))
        got = {c.dst for c in rep.calls_received(timeout=6)}
        out = [9001 in got, 9002 in got]
        for radio in (X, Y):
            time.sleep(HANG)
            hotspot.start_capture()
            rep.send_call(radio, 9001, 1, frames)
            time.sleep(HOLD)
            out.append(bool(hotspot.stop_capture().streams))
        assert out == what, (out, what)

    who = rep.peer_id if hasattr(rep, "peer_id") else rep.repeater_id
    try:
        assert reload(f"[Access]\nDefault = allow\nRule1 = {who}; modules=A; listen=no\n"), "urfd-a was not reloaded"
        time.sleep(1.0)
        reaches([False, True, False, False])
        assert reload(f"[Access]\nRule1 = {X}; talk=no\n"), "urfd-a was not reloaded"
        time.sleep(1.0)
        reaches([True, True, False, True])
    finally:
        reload("[Access]\nRule1 = -\n")
        time.sleep(1.0)
