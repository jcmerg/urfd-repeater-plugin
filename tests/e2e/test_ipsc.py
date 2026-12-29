"""Group ipsc of urfd-ng's e2e suite: urfd-a's IPSC master (ipsc.so) against Python IPSC peers
(clients/ipsc_peer.py) and DMRlink's playback.py (run_ipsc.sh starts it as peer 123456).

urfd-a (overlay/ipsc/urfd-a/urfd.ini): [IPSC] on UDP 56002, MasterId 123000, AuthKey
0123456789ABCDEF, KeepaliveTimeout 10 s, FallbackDmrId 1234567; TG9001 = A on TS1, TG9002 = B
on TS2, TG9003 = C, TG9990 = Z (the echo); repeaters 123456, 123457 and 123458 have TS1=9001
and TS2=9002 as their static TGs. The hotspots are the suite's MMDVM logins ([MMDVM] of
urfd-a, their callsigns from its dmrid.dat).

The Python peers are 123457 and 123458; their radios are 1234567 and 1234568 (in no ID
database: urfd calls them N0CALL with that ID). DMRlink records a call on TG 9002, TS2 and
plays it back 2 s after its end: a hotspot call on 9002 comes back once more, so the tests
that make one wait for that before the next test (wait_playback).

test_reload_keeps_sessions and test_colour_code_learned need run_ipsc.sh on the host (it applies the ini fragment and
sends urfd-a the SIGHUP). Results: /e2e/out/results/ipsc/<test>.json (+ .wav).
"""
import json
import os
import statistics
import threading
import time
from contextlib import contextmanager

import numpy as np
import pytest

import audio
import floors
import private_watch as private
from base import Admin, env_host, last_heard_list
from clients.dmr import MMDVMClient, encode_pcm, gps_info_lc, load_dmrid
from clients.dstar import DExtraClient
from ipsc_peer import IpscPeer

HOST = env_host("URFD_A")
PORT = 56002
KEY = "0123456789ABCDEF"
MASTER_ID = 123000
DMRLINK = 123456
PEER_A, PEER_B = 123457, 123458
SRC_A, SRC_B = 1234567, 1234568
HOTSPOT, HOTSPOT2 = 1234001, 1234002      # [MMDVM] logins of urfd-a (password secret)
# a radio in urfd-a's dmrid.dat, logged in nowhere: urfd takes a call's voice header only from
# a radio it knows (as on [MMDVM]), so a call without voice (a link, TG 4000) needs one
RADIO_KNOWN = 1234006
# a radio of dmrid.dat that sends its position (test_radio_gps_last_heard): 48 51.50 N 2 17.70 E
RADIO_GPS = 1234108
GPS = (48.8583, 2.295)
GPS_LOCATOR = "JN18du"
SILENCE72 = bytes.fromhex("ACAA40200044408080")   # the DMR AMBE+2 silence frame
STACK = os.environ.get("IPSC_STACK", "ipsc")
GROUP_DIR = f"/e2e/out/stacks/{STACK}/ipsc"
OUT = "/e2e/out/results/ipsc"
HOLD = 1.9                 # urfd's STREAM_TIMEOUT 1.6 s + margin, before the next call on a module
KEEPALIVE_TIMEOUT = 10     # [IPSC] KeepaliveTimeout of the overlay
DMRLINK_PAUSE = 2.0        # playback.py waits this long after a call before it plays it back

DMRID = load_dmrid()


# ---------------------------------------------------------------- helpers

def save(name, data, pcm=None):
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, name + ".json"), "w") as f:
        json.dump(data, f, indent=1, default=lambda o: o.item() if hasattr(o, "item") else str(o))
    if pcm is not None and len(pcm):
        audio.save_wav(os.path.join(OUT, name + ".wav"), pcm)


def fixture(seconds=3, name="en_male"):
    p = audio.load_fixture(name)
    return p[: int(seconds * audio.FS)]


_loopback = {}


def loopback_pesq(pcm):
    """The DMR vocoder's own encode and decode of the sample (test_dmr.py's reference)."""
    if len(pcm) not in _loopback:
        _loopback[len(pcm)] = audio.quality(pcm, audio.decode("dmr", encode_pcm(pcm)))["pesq"]
    return _loopback[len(pcm)]


def admin():
    return Admin(HOST)


def repeaters():
    r = admin().cmd("ipsc_list") or {}
    return {x["id"]: x for x in r.get("repeaters", [])}


def wait_for(pred, timeout=5.0, step=0.2):
    end = time.monotonic() + timeout
    while True:
        v = pred()
        if v or time.monotonic() >= end:
            return v
        time.sleep(step)


def callsign(dmrid):
    return DMRID[dmrid][0]


@contextmanager
def peers(*specs):
    """specs: (peer id, key[, colour code]) or a peer id (the group's key, colour code 1); all
    registered, all deregistered and closed at the end."""
    ps = []
    try:
        for s in specs:
            pid, key, cc = (tuple(s) + (1,))[:3] if isinstance(s, tuple) else (s, KEY, 1)
            p = IpscPeer(HOST, PORT, pid, key, cc=cc)
            ps.append(p)
            assert p.register(), f"peer {pid}: no MASTER_REG_REPLY"
        # the master hands the repeater to urfd in the same datagram; the admin list shows it
        wait_for(lambda: all(p.peer_id in repeaters() for p in ps), 3.0)
        yield ps
    finally:
        for p in ps:
            try:
                if p.registered:
                    p.deregister(1.0)
            except Exception:
                pass
            p.close()
        time.sleep(0.2)


@contextmanager
def hotspot(dmrid, module, **kw):
    """An MMDVM hotspot of the suite linked to the module's TG (TS2), logged out at the end."""
    h = MMDVMClient(HOST, dmrid=dmrid, callsign=callsign(dmrid), password="secret", module=module, **kw)
    try:
        h.connect()
        yield h
    finally:
        try:
            h.disconnect()
        except Exception:
            pass
        time.sleep(0.2)


def longest(cap):
    s = [x for x in cap.streams if x.frames]
    return max(s, key=lambda x: len(x.frames)) if s else None


def call_pcm(call):
    return audio.decode("dmr", call.frames) if call and call.frames else audio.np.zeros(0, dtype=audio.np.int16)


def gaps_ms(call):
    return [round((b - a) * 1000, 1) for a, b in zip(call.arrivals, call.arrivals[1:])]


def call_summary(c):
    g = gaps_ms(c)
    return {"src": c.src, "dst": c.dst, "ts": c.ts, "private": c.private, "head": c.head, "heads": c.heads,
            "term": c.term, "frames": len(c.frames), "bursts": len(c.arrivals),
            "duration_s": round(c.t_end - c.t_start, 2), "t_start": round(c.t_start, 3), "t_end": round(c.t_end, 3),
            "talker_alias": c.talker_alias,
            "emb_voice_lcs": c.emb_voice_lcs[:3], "head_lc": c.head_lc, "master_id": c.master_id,
            "gap_median_ms": statistics.median(g) if g else None, "gap_max_ms": max(g) if g else None}


def link(peer, tg, ts, private=False, src=RADIO_KNOWN):
    """Key up briefly (voice header and terminator), as a radio does to link a slot."""
    peer.send_call(src, tg, ts, [], private=private)
    time.sleep(HOLD)


def wait_playback(call_s):
    """DMRlink plays a call on TG 9002 back 2 s after its end: wait until that is over."""
    time.sleep(DMRLINK_PAUSE + call_s + HOLD + 1.0)


def urfd_log():
    try:
        with open(os.path.join(GROUP_DIR, "logs", "urfd-a.log"), errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def dmrlink_log():
    try:
        with open(os.path.join(GROUP_DIR, "logs", "dmrlink.log"), errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def reload_urfd(fragment, timeout=20.0):
    """Applies an ini fragment to urfd-a's urfd.ini and sends urfd-a SIGHUP (run_ipsc.sh does it
    on the host); True when that worked."""
    req, done = os.path.join(GROUP_DIR, "reload.request"), os.path.join(GROUP_DIR, "reload.done")
    if os.path.exists(done):
        os.remove(done)
    with open(req + ".tmp", "w") as f:
        f.write(fragment)
    os.rename(req + ".tmp", req)
    if not wait_for(lambda: os.path.exists(done), timeout, 0.2):
        return False
    with open(done) as f:
        ok = f.read().strip() == "0"
    os.remove(done)
    return ok


# ---------------------------------------------------------------- registration

def test_register_and_dashboard():
    """A peer registers: the master's ID in the replies, its own entry in the peer list, the
    admin's status lists it under IPSC with the modules of its static TGs."""
    with peers(PEER_A) as (p,):
        assert p.master_id == MASTER_ID
        # PEER_LIST_REPLY: the repeater's own entry (ID, IPv4, port, mode)
        assert p.peer_list is not None and int.from_bytes(p.peer_list[5:7], "big") == 11
        assert int.from_bytes(p.peer_list[7:11], "big") == PEER_A
        assert p.alive()
        st = admin().cmd("status")
        rows = {r["id"]: r for r in st.get("ipsc_repeaters", [])}
        plugins = {x.get("name"): x for x in st.get("plugins", [])}
        save("register_and_dashboard", {"status_ipsc": rows.get(PEER_A), "plugin": plugins.get("IPSC"),
                                        "ipsc_active": st.get("ipsc_active")})
        assert st.get("ipsc_active") is True
        assert plugins.get("IPSC", {}).get("active") is True
        r = rows.get(PEER_A)
        assert r, rows
        assert r["ts1"] == "A" and r["ts2"] == "B", r
        assert r["ip"] == os.environ.get("RUNNER_IP", r["ip"]) and r["port"] == p.sock.getsockname()[1]
        assert "TS1:IPSC" in r["mode"] and "TS2:IPSC" in r["mode"], r
        assert PEER_A in repeaters()
        assert p.deregister()
    assert wait_for(lambda: PEER_A not in repeaters(), 3.0)


def test_bad_key_refused():
    """A peer with a wrong key, or with none, gets no reply and is not listed."""
    bad = IpscPeer(HOST, PORT, PEER_B, "FEDCBA9876543210")
    none = IpscPeer(HOST, PORT, PEER_B, "")
    try:
        assert not bad.register(2.0)
        assert not bad.alive(1.0)
        assert not none.register(2.0)
        listed = repeaters()
        save("bad_key_refused", {"listed": list(listed), "bad_digest_rx": bad.bad_digest})
        assert PEER_B not in listed
    finally:
        bad.close()
        none.close()


# ---------------------------------------------------------------- voice

@pytest.mark.needs_ambe
def test_repeater_to_hotspot():
    """A 3 s call from the peer on TG 9001, TS1 reaches a hotspot on TG 9001 with the radio's ID,
    through tcd on module A: the floor of test_dmr.py's DMR -> DMR on A."""
    pcm = fixture(3)
    frames = encode_pcm(pcm)
    with peers(PEER_A) as (p,), hotspot(HOTSPOT, "A") as hs:
        hs.start_capture()
        p.send_call(SRC_A, 9001, 1, frames)
        hs.wait_quiet(1.5, timeout=15)
        cap = hs.stop_capture()
    s = longest(cap)
    floor = loopback_pesq(pcm) - floors.get("dmr_loopback_margin")
    q = audio.quality(pcm, cap.pcm(), label="repeater_to_hotspot")
    save("repeater_to_hotspot", {"quality": q, "loopback_pesq": loopback_pesq(pcm), "pesq_floor": floor,
                                 "sent_frames": len(frames), "summary": cap.summary()}, cap.pcm())
    assert s is not None, cap.summary()
    assert s.meta["src_id"] == SRC_A and s.meta["dst_id"] == 9001, s.meta
    assert s.ended
    assert q.get("ok") and q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q


@pytest.mark.needs_ambe
def test_hotspot_to_repeater_paced():
    """A hotspot call on TG 9002 reaches the peer on TS2, paced at the repeater's 60 ms: the
    median gap between voice bursts 60 +- 5 ms, none over 130 ms; voice header and terminator;
    the talker alias of the embedded LC is the hotspot's callsign (urfd's alias: callsign and
    name)."""
    # 5 s: urfd's alias (4 blocks in every other superframe) is complete after 8 superframes
    pcm = fixture(5)
    with peers(PEER_A) as (p,), hotspot(HOTSPOT, "B") as hs:
        p.clear()
        hs.send_pcm(pcm)
        calls = p.calls_received(timeout=10, quiet=1.0)
        mine = [c for c in calls if c.src == HOTSPOT and c.ts == 2]
        c = max(mine, key=lambda c: len(c.frames)) if mine else None
        g = gaps_ms(c) if c else []
        q = audio.quality(pcm, call_pcm(c), label="hotspot_to_repeater") if c else {}
        save("hotspot_to_repeater_paced", {"calls": [call_summary(x) for x in calls], "gaps_ms": g, "quality": q},
             call_pcm(c))
        wait_playback(5)
    assert c is not None, [call_summary(x) for x in calls]
    assert c.dst == 9002 and c.master_id == MASTER_ID and not c.private
    assert c.head and c.term, call_summary(c)
    assert len(c.arrivals) >= 78, call_summary(c)
    assert abs(statistics.median(g) - 60.0) <= 5.0, g
    assert max(g) <= 130.0, g
    assert c.talker_alias is not None and c.talker_alias.split()[0] == callsign(HOTSPOT), call_summary(c)
    assert q.get("ok") and q["coverage"] > 0.9, q


# the AMBE frame the master fills an empty slot with
SILENCE_72 = bytes.fromhex("ACAA40200044408080")


def test_hotspot_to_repeater_long_call():
    """A 40 s hotspot call on TG 9001 reaches the peer on TS1 whole: every burst the hotspot sent,
    no silence filled in, the mean gap 60 +- 1 ms. A wire slower than the real-time source fills
    the delivery backlog, and its bound drops whole superframes (62 ms a burst lost 15 of 667)."""
    secs = 40
    pcm = audio.load_fixture("en_male")
    pcm = np.tile(pcm, int(secs * audio.FS / len(pcm)) + 1)[: int(secs * audio.FS)]
    with peers(PEER_A) as (p,), hotspot(HOTSPOT, "A") as hs:
        p.clear()
        info = hs.send_pcm(pcm)
        calls = p.calls_received(timeout=15, quiet=1.5)
    sent = len(info["sent_frames"]) // 3
    mine = [c for c in calls if c.src == HOTSPOT and c.ts == 1]
    c = max(mine, key=lambda c: len(c.frames)) if mine else None
    g = gaps_ms(c) if c else []
    silence = sum(1 for f in c.frames if bytes(f) == SILENCE_72) // 3 if c else 0
    save("hotspot_to_repeater_long_call", {"calls": [call_summary(x) for x in calls], "sent_bursts": sent,
                                           "silence_bursts": silence,
                                           "gap_mean_ms": round(statistics.mean(g), 2) if g else None})
    assert c is not None and len(mine) == 1, [call_summary(x) for x in calls]
    assert c.head and c.term, call_summary(c)
    assert len(c.arrivals) == sent, (len(c.arrivals), sent)
    assert silence == 0, silence
    assert abs(statistics.mean(g) - 60.0) <= 1.0, statistics.mean(g)


@pytest.mark.needs_ambe
def test_dstar_to_repeater():
    """A DExtra call on module A reaches the peer on TS1, TG 9001, through tcd; the D-Star caller
    has no DMR ID, so it goes out with [IPSC] FallbackDmrId."""
    pcm = fixture(3)
    with peers(PEER_A) as (p,):
        dx = DExtraClient(HOST, callsign="N0CALL", module="A")
        try:
            dx.connect()
            time.sleep(0.5)
            p.clear()
            dx.send_pcm(pcm)
            calls = p.calls_received(timeout=10, quiet=1.5)
        finally:
            dx.disconnect()
    c = max(calls, key=lambda c: len(c.frames)) if calls else None
    q = audio.quality(pcm, call_pcm(c), label="dstar_to_repeater") if c else {}
    floor = floors.get("dstar_dmr_tandem")
    save("dstar_to_repeater", {"calls": [call_summary(x) for x in calls], "quality": q, "pesq_floor": floor},
         call_pcm(c))
    assert c is not None
    assert c.ts == 1 and c.dst == 9001 and c.src == SRC_A, call_summary(c)
    assert c.head and c.term
    assert q.get("ok") and q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q


@pytest.mark.needs_ambe
def test_two_repeaters_same_tg():
    """Two repeaters key up on TG 9001 at the same time: module A carries one stream, the other
    repeater gets it, the one that won hears nothing of its own. Then the other one talks and
    the first one gets its voice: each gets the other's voice, none its own."""
    pcm = fixture(3)
    frames = encode_pcm(pcm)
    res = {}
    with peers(PEER_A, PEER_B) as (a, b), hotspot(HOTSPOT, "A") as hs:
        src = {a.peer_id: SRC_A, b.peer_id: SRC_B}
        a.clear(); b.clear()
        hs.start_capture()
        go = threading.Event()
        ths = [threading.Thread(target=x.send_call, args=(src[x.peer_id], 9001, 1, frames),
                                kwargs={"start_event": go}) for x in (a, b)]
        for t in ths:
            t.start()
        go.set()
        for t in ths:
            t.join()
        hs.wait_quiet(1.5, timeout=15)
        cap = hs.stop_capture()
        ca, cb = a.calls_received(3, quiet=1.0), b.calls_received(3, quiet=1.0)
        streams = [s for s in cap.streams if s.frames]
        res["both"] = {"hotspot": cap.summary(), str(a.peer_id): [call_summary(x) for x in ca],
                       str(b.peer_id): [call_summary(x) for x in cb]}
        save("two_repeaters_same_tg", res)
        assert len(streams) == 1, res
        winner_src = streams[0].meta["src_id"]
        assert winner_src in (SRC_A, SRC_B)
        winner, loser = (a, b) if winner_src == SRC_A else (b, a)
        wc, lc = (ca, cb) if winner is a else (cb, ca)
        # no echo of its own voice, the other's voice in full
        assert not [x for x in wc if x.frames], res
        heard = [x for x in lc if x.frames]
        assert len(heard) == 1 and heard[0].src == winner_src and heard[0].ts == 1 and heard[0].dst == 9001, res
        assert len(heard[0].frames) >= len(frames) - 12, res
        time.sleep(HOLD)
        # the other one alone
        winner.clear(); loser.clear()
        loser.send_call(src[loser.peer_id], 9001, 1, frames)
        cw, cl = winner.calls_received(10, quiet=1.5), loser.calls_received(2, quiet=1.0)
        res["second"] = {"winner": [call_summary(x) for x in cw], "loser": [call_summary(x) for x in cl]}
        save("two_repeaters_same_tg", res)
        got = [x for x in cw if x.frames]
        assert len(got) == 1 and got[0].src == src[loser.peer_id], res
        assert len(got[0].frames) >= len(frames) - 12, res
        assert not [x for x in cl if x.frames], res
        q = audio.quality(pcm, call_pcm(got[0]), label="two_repeaters_second")
        res["second_quality"] = q
        save("two_repeaters_same_tg", res)
        assert q.get("ok") and q["coverage"] > 0.9, q


def test_dial_a_tg_private_call():
    """A private call from a repeater to TG 9003 makes module C its TS2 dynamic module, as a group
    call on 9003 does (Dial-a-TG)."""
    with peers(PEER_A, PEER_B) as (a, b):
        link(a, 9003, 2, private=True)
        link(b, 9003, 2)
        rows = repeaters()
        save("dial_a_tg_private_call", {"rows": {k: rows[k] for k in (PEER_A, PEER_B) if k in rows},
                                        "log": [l for l in urfd_log().splitlines() if "9003" in l][-6:]})
        assert rows[PEER_A]["ts2"] == "BC", rows[PEER_A]
        assert rows[PEER_B]["ts2"] == "BC", rows[PEER_B]
        assert rows[PEER_A]["ts1"] == "A"


def test_radio_gps_last_heard():
    """A radio's GPS Info LC in the embedded LC of a repeater's call (in every other superframe)
    reaches urfd-a's last heard as a locator: urfd reads it (ReadsDmrGps), as from a hotspot."""
    cs = callsign(RADIO_GPS)
    with peers(PEER_A) as (p,):
        p.send_call(RADIO_GPS, 9001, 1, [SILENCE72] * 150, extra_lcs=[gps_info_lc(*GPS)])
        time.sleep(HOLD)

    def entry():
        for e in last_heard_list(HOST):
            if e.get("callsign", "").strip() == cs and e.get("locator"):
                return e
        return None
    e = wait_for(entry, 10.0, 0.5)
    save("radio_gps_last_heard", {"callsign": cs, "last_heard": e})
    assert e and e.get("locator") == GPS_LOCATOR, e


@pytest.mark.needs_ambe
def test_parrot():
    """TG 9990 is the echo module Z: a call from the peer comes back to the peer once it ended."""
    pcm = fixture(4)
    with peers(PEER_A) as (p,):
        p.clear()
        p.send_call(SRC_A, 9990, 2, encode_pcm(pcm))
        t_end = time.monotonic()
        time.sleep(2.0)
        calls = p.calls_received(timeout=25, quiet=2.0)
    c = max(calls, key=lambda c: len(c.frames)) if calls else None
    q = audio.quality(pcm, call_pcm(c), label="parrot") if c else {}
    floor = floors.get("dmr_echo")
    save("parrot", {"calls": [call_summary(x) for x in calls], "quality": q, "pesq_floor": floor, "raw": p.raw,
                    "delay_s": round(c.t_start - t_end, 2) if c else None}, call_pcm(c))
    assert c is not None
    assert c.ts == 2 and c.dst == 9990 and c.t_start > t_end, call_summary(c)
    assert c.head and c.term
    assert q.get("ok") and q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q


def test_tg4000_and_dynamic():
    """A group call on TG 9003 makes module C the TS2 dynamic module; a private call to 4000
    drops it, the static module B stays."""
    with peers(PEER_A) as (p,):
        link(p, 9003, 2)
        before = repeaters()[PEER_A]
        link(p, 4000, 2, private=True)
        after = repeaters()[PEER_A]
        save("tg4000_and_dynamic", {"after_9003": before, "after_4000": after})
        assert before["ts2"] == "BC", before
        assert after["ts2"] == "B" and after["ts1"] == "A", after


@pytest.mark.needs_ambe
def test_keepalive_timeout_drops_repeater():
    """A repeater goes silent in the middle of its call: no more voice, no terminator, no
    keep-alive. urfd closes the call's stream (the hotspot gets its end), the master removes
    the repeater KeepaliveTimeout (10 s) after its last packet, the admin list and status drop
    it and the voice of a hotspot towards it stops."""
    pcm = fixture(6)
    frames = encode_pcm(pcm)
    res = {}
    with hotspot(HOTSPOT, "A") as hs, hotspot(HOTSPOT2, "A") as hs2, peers(PEER_A) as (p,):
        p.keepalive = False
        hs.start_capture()
        p.send_call(SRC_A, 9001, 1, frames, stop_after=40)    # 2.4 s, then nothing
        t_last = time.monotonic()
        # a hotspot talks towards the silent repeater (TS1, module A) from 2.5 s on, for 12 s
        time.sleep(2.5)
        p.clear()
        talk = threading.Thread(target=hs2.send_pcm, args=(fixture(12),))
        talk.start()
        t_gone = None
        while time.monotonic() - t_last < KEEPALIVE_TIMEOUT + 5:
            if PEER_A not in repeaters():
                t_gone = time.monotonic()
                break
            time.sleep(0.25)
        st = admin().cmd("status")
        talk.join()
        cap = hs.stop_capture()
        calls = p.calls_received(timeout=2, quiet=0.5)
        voice = [t for c in calls for t in c.arrivals]
        p.registered = False
        own = [s for s in cap.streams if s.meta.get("src_id") == SRC_A]
        removed = [l for l in urfd_log().splitlines() if f"repeater {PEER_A} removed" in l]
        res = {"gone_after_s": round(t_gone - t_last, 2) if t_gone else None,
               "hotspot": cap.summary(), "to_repeater": [call_summary(c) for c in calls],
               "last_voice_to_repeater_after_s": round(max(voice) - t_last, 2) if voice else None,
               "status_ipsc_repeaters": [r.get("id") for r in st.get("ipsc_repeaters", [])],
               "log": removed}
        save("keepalive_timeout_drops_repeater", res)
    assert own and own[0].ended and len(own[0].frames) >= 100, res
    assert t_gone is not None, res
    assert KEEPALIVE_TIMEOUT - 1 <= t_gone - t_last <= KEEPALIVE_TIMEOUT + 3, res
    assert PEER_A not in res["status_ipsc_repeaters"], res
    assert any("timeout" in l for l in removed), res
    # the hotspot's voice reached the repeater until it was removed, and stopped then
    assert voice and max(voice) - t_last >= KEEPALIVE_TIMEOUT - 3, res
    assert max(voice) <= t_gone + 0.5, res


@pytest.mark.needs_ambe
def test_dmrlink_playback():
    """DMRlink (independent IPSC code) is registered as peer 123456: it records a hotspot call on
    TG 9002 and plays it back through urfd, and the hotspot hears its own call again."""
    rows = repeaters()
    assert DMRLINK in rows, rows
    assert rows[DMRLINK]["ts1"] == "A" and rows[DMRLINK]["ts2"] == "B", rows[DMRLINK]
    pcm = fixture(3)
    with hotspot(HOTSPOT, "B") as hs:
        hs.start_capture()
        info = hs.send_pcm(pcm)
        t_end = time.monotonic()
        time.sleep(DMRLINK_PAUSE + 1.0)
        hs.wait_quiet(2.0, timeout=20)
        cap = hs.stop_capture()
    s = longest(cap)
    q = audio.quality(pcm, cap.pcm(), label="dmrlink_playback")
    floor = floors.get("dmr_echo")
    log = [l for l in dmrlink_log().splitlines() if "transmission" in l][-4:]
    save("dmrlink_playback", {"summary": cap.summary(), "quality": q, "pesq_floor": floor,
                              "loopback_pesq": loopback_pesq(pcm), "sent_frames": len(info["sent_frames"]),
                              "delay_s": round(s.t_start - t_end, 2) if s else None, "dmrlink_log": log},
         cap.pcm())
    assert s is not None, cap.summary()
    assert s.meta["src_id"] == HOTSPOT and s.meta["dst_id"] == 9002 and s.ended, s.meta
    assert s.t_start - t_end >= DMRLINK_PAUSE - 0.5
    assert len(s.frames) >= len(info["sent_frames"]) - 12, cap.summary()
    assert q.get("ok") and q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q
    assert any("Playing back transmission from subscriber: %d" % HOTSPOT in l for l in log), log


@pytest.mark.needs_ambe
def test_reload_keeps_sessions():
    """SIGHUP with one more TG (9004 = D on TS1): the repeaters stay registered (the same
    sessions, DMRlink too) and a call on the new TG reaches module D."""
    pcm = fixture(2)
    frames = encode_pcm(pcm)
    res = {}
    with peers(PEER_A) as (p,), hotspot(HOTSPOT2, "D") as hs:
        before = repeaters()
        log0 = len(urfd_log().splitlines())
        # TG 9004 is not mapped yet: not on module D
        hs.start_capture()
        p.send_call(SRC_A, 9004, 1, frames)
        hs.wait_quiet(1.5, timeout=10)
        cap0 = hs.stop_capture()
        time.sleep(HOLD)
        try:
            assert reload_urfd("[IPSC]\nTG9004 = D,TS1\n"), "run_ipsc.sh did not reload urfd-a"
            time.sleep(1.0)
            after = repeaters()
            during = [l for l in urfd_log().splitlines()[log0:] if " registered from " in l or " removed (" in l]
            tgs = admin().cmd("tg_list", protocol="ipsc") or {}
            alive = p.alive()
            hs.start_capture()
            p.send_call(SRC_A, 9004, 1, frames)
            hs.wait_quiet(1.5, timeout=10)
            cap = hs.stop_capture()
        finally:
            reload_urfd("[IPSC]\nTG9004 = -\n")
            time.sleep(1.0)
        s = longest(cap)
        q = audio.quality(pcm, cap.pcm(), label="reload_new_tg")
        res = {"before": {k: before[k].get("since") for k in before}, "after": {k: after[k].get("since") for k in after},
               "tg_9004": [m for m in tgs.get("mappings", []) if m.get("tg") == 9004],
               "before_reload": cap0.summary(), "after_reload": cap.summary(), "quality": q, "alive": alive,
               "log_during_reload": during}
        save("reload_keeps_sessions", res, cap.pcm())
    assert not [x for x in cap0.streams if x.frames], res
    for pid in (PEER_A, DMRLINK):
        assert pid in before and pid in after, res
        # the same session: its registration time (whole seconds, computed from the steady clock
        # on each call, so it may move by one) and no new registration or removal in urfd's log
        assert abs(after[pid]["since"] - before[pid]["since"]) <= 1, res
    assert not res["log_during_reload"], res
    assert alive
    assert res["tg_9004"] and res["tg_9004"][0]["module"] == "D", res
    assert s is not None and s.meta["src_id"] == SRC_A, res
    assert q.get("ok") and q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= loopback_pesq(pcm) - 0.1, q


# ---------------------------------------------------------------- private calls ([Private], clients/private_watch.py)

@pytest.fixture(scope="module")
def speech():
    """4 s, whole bursts"""
    pcm = fixture(4)
    pcm = pcm[: len(pcm) - len(pcm) % (3 * audio.FRAME)]
    return pcm, encode_pcm(pcm)


@pytest.mark.needs_ambe
def test_private_there_and_back(speech):
    with peers(PEER_A) as (p,), hotspot(HOTSPOT, "A") as a, hotspot(HOTSPOT2, "A") as b:
        time.sleep(HOLD)
        private.there_and_back(HOST, p, "IPSC", a, b, speech[1])


@pytest.mark.needs_ambe
def test_private_both_slots(speech):
    with peers(PEER_A) as (p,), hotspot(HOTSPOT, "A") as a, hotspot(HOTSPOT2, "A") as b:
        private.both_slots(HOST, p, "IPSC", a, b, speech[1])


@pytest.mark.needs_ambe
def test_private_across_slots(speech):
    with peers(PEER_A) as (p,):
        private.across_slots(HOST, p, "IPSC", speech[1])


@pytest.mark.needs_ambe
def test_private_refused(speech):
    with peers(PEER_A) as (p,), hotspot(HOTSPOT, "C") as a, hotspot(HOTSPOT2, "A") as b:
        private.refused(HOST, p, "IPSC", a, b, speech[1])


@pytest.mark.needs_ambe
def test_private_m17(speech):
    with peers(PEER_A) as (p,):
        private.with_m17(HOST, p, "IPSC", speech[1], speech[0])


@pytest.mark.needs_ambe
def test_private_repeater_gone(speech):
    with peers(PEER_A) as (p,), hotspot(HOTSPOT, "A") as a:
        private.cut_when_gone(HOST, p, "IPSC", a, speech[1], p.deregister)


@pytest.mark.needs_ambe
def test_private_off(speech):
    with peers(PEER_A) as (p,), hotspot(HOTSPOT, "A") as a:
        private.switched_off(HOST, p, reload_urfd, a, speech[1], "IPSC: 0x84 from ")


def test_private_messages():
    with peers(PEER_A) as (p,), hotspot(HOTSPOT, "A") as a, hotspot(HOTSPOT2, "A") as b:
        assert p.reg_reply[9] == 0x0D      # the master offers data
        private.heard(p, (private.X, 1))
        private.messages(HOST, p, "IPSC", a, b)


def test_private_messages_both_slots():
    with peers(PEER_A) as (p,), hotspot(HOTSPOT, "A") as a, hotspot(HOTSPOT2, "A") as b:
        private.messages_both_slots(HOST, p, "IPSC", a, b)


@pytest.mark.needs_ambe
def test_private_message_then_call(speech):
    with peers(PEER_A) as (p,), hotspot(HOTSPOT, "A") as a:
        private.message_then_call(HOST, p, "IPSC", a, speech[1])


@pytest.mark.needs_ambe
def test_private_message_waits(speech):
    with peers(PEER_A) as (p,), hotspot(HOTSPOT, "A") as a:
        private.message_waits(HOST, p, "IPSC", a, speech[1], p.deregister)


def test_group_texts():
    with peers(PEER_A, PEER_B) as (p, q), hotspot(HOTSPOT, "A") as a, hotspot(HOTSPOT2, "C") as b:
        private.group_texts(HOST, p, "IPSC", a, b, q)


def test_configured_callsign():
    with peers(PEER_A):
        private.configured_callsign(reload_urfd, "IPSC", PEER_A, lambda: repeaters()[PEER_A], urfd_log)


def test_private_messages_m17():
    with peers(PEER_A) as (p,):
        private.texts_with_m17(HOST, p, "IPSC")


def test_services_and_positions():
    with peers(PEER_A) as (p,):
        private.services_and_positions(HOST, p, "IPSC", reload_urfd)


def test_access():
    with peers(PEER_A) as (p,), hotspot(HOTSPOT, "A") as a, hotspot(HOTSPOT2, "B") as b:
        private.access(HOST, p, reload_urfd, a, b, [SILENCE72] * 60)


# ---------------------------------------------------------------- colour code

def sent_colour_codes(c):
    """The colour codes of what the master sent in a call: the slot type of the voice header and
    terminator, the EMBs of bursts B..F."""
    return {"head": c.head_cc, "term": c.term_cc, "emb": sorted(c.emb_ccs)}


def test_colour_code_learned():
    """[IPSC] ColourCode = 2 and the peer on colour code 3 (its voice header, terminator and the
    EMBs of its bursts B..F). Before it has transmitted, a hotspot call reaches it on the
    configured 2 and the admin lists colour code 2 from "default". After one call of its own the
    master has learned 3 (logged once), lists it as "learned", and the next hotspot call reaches
    it on 3."""
    pcm = fixture(2)
    frames = encode_pcm(pcm)
    res = {}
    assert reload_urfd("[IPSC]\nColourCode = 2\n"), "run_ipsc.sh did not reload urfd-a"
    try:
        time.sleep(1.0)
        with peers((PEER_A, KEY, 3)) as (p,), hotspot(HOTSPOT, "A") as hs:
            log0 = len(urfd_log().splitlines())
            row_before = repeaters().get(PEER_A)
            p.clear()
            hs.send_pcm(pcm)
            before = p.calls_received(timeout=10, quiet=1.5)
            time.sleep(HOLD)
            p.send_call(SRC_A, 9001, 1, frames)
            time.sleep(HOLD)
            row_after = repeaters().get(PEER_A)
            p.clear()
            hs.send_pcm(pcm)
            after = p.calls_received(timeout=10, quiet=1.5)
            time.sleep(HOLD)
        learned = [l for l in urfd_log().splitlines()[log0:] if f"repeater {PEER_A} is on colour code" in l]
        mine_before = [c for c in before if c.src == HOTSPOT and c.frames]
        mine_after = [c for c in after if c.src == HOTSPOT and c.frames]
        res = {"row_before": row_before, "row_after": row_after, "log": learned,
               "before": [call_summary(c) | {"cc": sent_colour_codes(c)} for c in before],
               "after": [call_summary(c) | {"cc": sent_colour_codes(c)} for c in after]}
        save("colour_code_learned", res)
    finally:
        reload_urfd("[IPSC]\nColourCode = -\n")
        time.sleep(1.0)
    assert row_before and row_before["colour_code"] == 2 and row_before["colour_code_source"] == "default", res
    assert mine_before and mine_before[0].head and mine_before[0].term, res
    assert sent_colour_codes(mine_before[0]) == {"head": 2, "term": 2, "emb": [2]}, res
    assert row_after and row_after["colour_code"] == 3 and row_after["colour_code_source"] == "learned", res
    assert len(learned) == 1 and "colour code 3" in learned[0], res
    assert mine_after and mine_after[0].head and mine_after[0].term, res
    assert sent_colour_codes(mine_after[0]) == {"head": 3, "term": 3, "emb": [3]}, res
