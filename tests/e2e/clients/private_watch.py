"""What urfd-a shows of a private call or message, for test_ipsc.py and test_hytera.py: its log lines, and
that neither station shows in the last heard list, a WebSocket event or the admin status."""
import asyncio
import json
import re
import threading
import time

from base import Admin, last_heard_list
from clients.dmr import load_dmrid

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
            want += [head + r"started, transcoded$", head + r"ended after \d+ s$"]
        rest = list(lines)
        for w in want:
            hit = [x for x in rest if re.match(w, x)]
            assert hit, (w, lines)
            rest.remove(hit[0])
        assert not rest, rest
        self.hidden({s for c in calls for s in c[:2]})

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


def switched_off(host, rep, reload, hotspot, frames):
    """[Private] Enable = false: as without private calls, no line and nothing on the air; a call to a TG
    still links its module (Dial-a-TG)"""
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
    want = ("started, transcoded", "cut: the repeater is gone", "ended after 1 s")
    assert len(lines) == 3 and all(x.endswith(e) for x, e in zip(lines, want)), lines
    assert len(streams) == 1 and streams[0].ended and 0 < len(streams[0].frames) < len(frames), streams
