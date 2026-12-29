"""Group hytera of urfd-ng's e2e suite: urfd-a's Hytera master (hytera.so) against a Python Hytera
repeater (clients/hytera_repeater.py, built from RYSEN's captures) and a second one that plays
calls back from a container (run_hytera.sh starts it as repeater 123458).

urfd-a (overlay/hytera/urfd-a/urfd.ini): [Hytera] on UDP 50000, MaxRepeaters 4 (service ports
50001-50008), KeepaliveTimeout 10 s, FallbackDmrId 1234567; TG9001 = A on TS1, TG9002 = B on TS2,
TG9003 = C, TG9990 = Z (the echo); repeater 123456 has TS1=9001 and TS2=9002 as its static TGs,
123458 TS2=9002. The hotspots are the suite's MMDVM logins ([MMDVM] of urfd-a, their callsigns
from its dmrid.dat).

The Python repeater is 123456 (Q0APA) from the runner's IP; the playback container is 123458
(Q0APB), which registered first and holds the first port pair. Neither ID is in the suite's
dmrid.dat. The radios 1234567 and 1234568 are in no ID database either. The playback repeater
records a group call on TG 9002, TS2 and plays it back 2 s after its end: a hotspot call on
9002 comes back once more, so the tests that make one wait for that (wait_playback).

The reload tests need run_hytera.sh on the host (it applies the ini fragment and sends urfd-a
the SIGHUP). Results: /e2e/out/results/hytera/<test>.json (+ .wav).
"""
import json
import os
import socket
import statistics
import threading
import time
from contextlib import contextmanager

import pytest

import audio
import floors
import private_watch as private
from base import Admin, env_host, last_heard_list
from clients.dmr import MMDVMClient, encode_pcm, gps_info_lc, load_dmrid, parse_data_burst
from clients.dstar import DExtraClient
from hytera_repeater import (CALL_GROUP, MEDIA_CALL_TYPE_OFFSET, REGISTRATION_REPLY,
                             RDAC_ID_RESPONSE_PREFIX, RDAC_STEP0_RESPONSE, RDAC_STEP1_RESPONSE,
                             HyteraRepeater, load_hex, payload_to_burst, rdac_channel, rdac_identity)
from ipsc_peer import IpscPeer

HOST = env_host("URFD_A")
RUNNER_IP = socket.gethostbyname(socket.gethostname())
SIM_IP = os.environ.get("HYTERA_SIM_IP", "")
RPT, RPT_CS = 123456, "Q0APA"           # the Python repeater
PLAYBACK, PLAYBACK_CS = 123458, "Q0APB"  # the playback container
HMTP_ID = 123457                         # the Python repeater as an HR1065 without RDAC
# a repeater ID that is in the suite's dmrid.dat: its RDAC callsign comes first
RPT_IN_DB = 1234018
SRC_A = 1234567
HOTSPOT, HOTSPOT2 = 1234001, 1234002     # [MMDVM] logins of urfd-a (password secret)
# a radio in urfd-a's dmrid.dat, logged in nowhere: urfd takes a call's voice header only from
# a radio it knows (as on [MMDVM]), so a call without voice (a link, TG 4000) needs one
RADIO_KNOWN = 1234006
# a radio of dmrid.dat that sends its position (test_radio_gps_last_heard): 48 51.50 N 2 17.70 E
RADIO_GPS = 1234108
GPS = (48.8583, 2.295)
GPS_LOCATOR = "JN18du"
SILENCE72 = bytes.fromhex("ACAA40200044408080")   # the DMR AMBE+2 silence frame
STACK = os.environ.get("HYTERA_STACK", "hytera")
GROUP_DIR = f"/e2e/out/stacks/{STACK}/hytera"
OUT = "/e2e/out/results/hytera"
HOLD = 1.9                 # urfd's STREAM_TIMEOUT 1.6 s + margin, before the next call on a module
KEEPALIVE_TIMEOUT = 10     # [Hytera] KeepaliveTimeout of the overlay
PLAYBACK_PAUSE = 2.0       # the playback repeater waits this long after a call before it plays it back
SLOT_HEADER, SLOT_TERM = 0x1111, 0x2222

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


def rows():
    r = admin().cmd("hytera_list") or {}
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


def ws_links(timeout=5.0):
    """The node clients ("links") of urfd-a's WebSocket (:10102) snapshot, as base.last_heard_list
    finds its list."""
    import asyncio
    import websockets

    def find(o):
        if isinstance(o, dict):
            if "links" in o and isinstance(o["links"], list):
                return o["links"]
            for v in o.values():
                r = find(v)
                if r is not None:
                    return r
        return None

    async def go():
        async with websockets.connect(f"ws://{HOST}:10102", open_timeout=timeout) as ws:
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                r = find(json.loads(await asyncio.wait_for(ws.recv(), timeout)))
                if r is not None:
                    return r
        return []
    return asyncio.run(go())


# the Python repeater, kept for the whole module; tests that restart it leave it as 123456 Q0APA
_rpt = None


def listed(rid, cs=None, hmtp=False):
    r = rows().get(rid)
    if not r:
        return None
    if hmtp:
        return r if r["mode"] == "HMTP" else None
    # the whole RDAC exchange: the channel is its last answer
    return r if r["rdac_callsign"] == cs and r["tx_mhz"] else None


def start_repeater(**kw):
    a = {"repeater_id": RPT, "callsign": RPT_CS}
    a.update(kw)
    r = HyteraRepeater(HOST, **a)
    assert r.start(), f"repeater {a['repeater_id']}: no registration reply or redirect"
    assert wait_for(lambda: listed(r.repeater_id, r.callsign, r.hmtp), 5.0), rows()
    return r


def rpt():
    global _rpt
    if _rpt is None:
        _rpt = start_repeater()
    return _rpt


def restart(**kw):
    """The repeater closes and registers again as a new one (new sockets, a fresh registration)."""
    global _rpt
    if _rpt is not None:
        _rpt.close()
        _rpt = None
    _rpt = start_repeater(**kw)
    return _rpt


@pytest.fixture(scope="module", autouse=True)
def _close_repeater():
    yield
    if _rpt is not None:
        _rpt.close()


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


@contextmanager
def dextra(module):
    dx = DExtraClient(HOST, callsign="N0CALL", module=module)
    try:
        dx.connect()
        time.sleep(0.5)
        yield dx
    finally:
        dx.disconnect()


def longest(cap):
    s = [x for x in cap.streams if x.frames]
    return max(s, key=lambda x: len(x.frames)) if s else None


def call_pcm(call):
    return audio.decode("dmr", call.frames) if call and call.frames else audio.np.zeros(0, dtype=audio.np.int16)


def gaps_ms(call):
    return [round((b - a) * 1000, 1) for a, b in zip(call.arrivals, call.arrivals[1:])]


def call_summary(c):
    g = gaps_ms(c)
    return {"src": c.src, "dst": c.dst, "ts": c.ts, "private": c.private, "header": c.header, "term": c.term,
            "sync_start": c.sync_start, "frames": len(c.frames), "bursts": len(c.arrivals),
            "duration_s": round(c.t_end - c.t_start, 2), "talker_alias": c.talker_alias,
            "head_lc": c.head_lc, "head_cc": c.head_cc, "term_lc": c.term_lc, "term_cc": c.term_cc,
            "first_voice_after_header_ms": round((c.arrivals[0] - c.t_head) * 1000, 1)
            if c.arrivals and c.t_head else None,
            "term_after_last_voice_ms": round((c.t_term - c.arrivals[-1]) * 1000, 1)
            if c.arrivals and c.t_term else None,
            "emb_voice_lcs": c.emb_voice_lcs[:8], "slots": [f"{s:04x}" for s in c.slots[:3]] +
            ["..."] + [f"{s:04x}" for s in c.slots[-2:]], "lengths": sorted(set(c.lengths)),
            "gap_median_ms": statistics.median(g) if g else None, "gap_max_ms": max(g) if g else None}


def link(r, tg, ts, private=False, src=RADIO_KNOWN):
    """Key up briefly (voice header and terminator), as a radio does to link a slot."""
    r.send_call(src, tg, ts, [], private=private)
    time.sleep(HOLD)


def wait_playback(call_s):
    """The playback repeater plays a call on TG 9002 back 2 s after its end: wait until that is over."""
    time.sleep(PLAYBACK_PAUSE + call_s + HOLD + 1.0)


def read_log(name):
    try:
        with open(os.path.join(GROUP_DIR, "logs", name), errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def urfd_log():
    return read_log("urfd-a.log")


def reload_urfd(fragment, timeout=20.0):
    """Applies an ini fragment to urfd-a's urfd.ini and sends urfd-a SIGHUP (run_hytera.sh does it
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


# ---------------------------------------------------------------- registration and identity

def test_register_identity_and_dashboard():
    """The repeater registers (the captured reply), gets the second port pair (the playback
    repeater holds the first), answers the RDAC exchange, and the admin's status lists it with
    the callsign it reported (the vendor path), firmware, model, frequencies and the modules of
    its static TGs."""
    r = rpt()
    st = admin().cmd("status")
    st_rows = {x["id"]: x for x in st.get("hytera_repeaters", [])}
    plugins = {x.get("name"): x for x in st.get("plugins", [])}
    row = st_rows.get(RPT)
    wait_for(lambda: min(r.ka_replies.values()) >= 1, 7.0)
    expected_rdac = [RDAC_STEP0_RESPONSE, RDAC_STEP1_RESPONSE, rdac_identity(RPT, RPT_CS), RDAC_ID_RESPONSE_PREFIX,
                     RDAC_STEP1_RESPONSE, rdac_identity(RPT, RPT_CS), RDAC_STEP1_RESPONSE, RDAC_STEP1_RESPONSE,
                     rdac_channel(), RDAC_STEP1_RESPONSE, rdac_channel()]
    save("register_identity_and_dashboard", {
        "status_hytera": row, "plugin": plugins.get("Hytera"), "hytera_active": st.get("hytera_active"),
        "redirect": [r.dmr_port, r.rdac_port], "reg_replies": [x.hex() for x in r.reg_replies],
        "keepalive_replies": r.ka_replies, "rdac_sent": len(r.rdac_sent), "runner_ip": RUNNER_IP})
    assert r.reg_replies and r.reg_replies[0] == REGISTRATION_REPLY, r.reg_replies
    assert (r.dmr_port, r.rdac_port) == (50003, 50004)
    assert st.get("hytera_active") is True and plugins.get("Hytera", {}).get("active") is True
    assert row, st_rows
    assert row["rdac_callsign"] == RPT_CS and row["callsign"] == RPT_CS, row
    assert row["firmware"] == "A9.00.00.000" and row["model"] == "RD985", row
    assert row["hardware"] == "RD985-00000000-000000-U1-0-A" and row["serial"] == "0000000001", row
    assert row["tx_mhz"] == "439.500" and row["rx_mhz"] == "430.500", row
    assert row["ts1"] == "A" and row["ts2"] == "B", row
    assert row["mode"] == "P2P", row
    assert row["ip"] == RUNNER_IP and row["p2p_port"] == r.port("p2p"), row
    assert (row["dmr_port"], row["rdac_port"]) == (50003, 50004), row
    assert RPT in rows()
    # the 13 responses of RYSEN's exchange: 00 (the keep-alive that starts it), these 11, and the
    # FA close, which the master never asks for (it keeps the session open for the D6 events)
    assert r.rdac_sent == expected_rdac, [x.hex() for x in r.rdac_sent]
    assert min(r.ka_replies.values()) >= 1, r.ka_replies


def test_second_repeater_own_pair():
    """The playback repeater (another IP) is listed with its own callsign, and the redirects gave
    it the first pair, 50001/50002."""
    rpt()
    row = rows().get(PLAYBACK)
    log = [l for l in read_log("hytera-sim.log").splitlines() if "registered:" in l]
    save("second_repeater_own_pair", {"row": row, "sim_log": log, "sim_ip": SIM_IP})
    assert row, rows()
    assert row["rdac_callsign"] == PLAYBACK_CS and row["callsign"] == PLAYBACK_CS, row
    assert not SIM_IP or row["ip"] == SIM_IP, row
    assert row["ts2"] == "B" and row["ts1"] == "", row
    assert any("redirect DMR 50001 RDAC 50002" in l for l in log), log


def test_invalid_vendor_callsign_falls_back():
    """An RDAC callsign urfd cannot take (N0CALL: four letters after the last digit) is shown as
    the repeater's, but its urfd callsign comes from the ID database or is the fallback R123456.
    The next registration with a valid one (Q0APA) refreshes it."""
    r = restart(callsign="N0CALL")
    bad = rows().get(RPT)
    r = restart(callsign=RPT_CS)
    good = rows().get(RPT)
    save("invalid_vendor_callsign_falls_back", {"n0call": bad, "q0apa": good})
    assert bad["rdac_callsign"] == "N0CALL", bad
    assert bad["callsign"] == (callsign(RPT) if RPT in DMRID else "R123456"), bad
    assert good["rdac_callsign"] == RPT_CS and good["callsign"] == RPT_CS, good


def test_vendor_callsign_beats_id_database():
    """A repeater whose ID is in the DMR ID database (1234018, with its dmrid.dat callsign) and whose RDAC
    callsign differs is urfd's client under its RDAC callsign."""
    try:
        restart(repeater_id=RPT_IN_DB, callsign=RPT_CS)
        row = rows().get(RPT_IN_DB)
        links = [x for x in ws_links() if x.get("callsign", "").strip() in (RPT_CS, callsign(RPT_IN_DB))]
        save("vendor_callsign_beats_id_database", {"row": row, "dmrid": DMRID.get(RPT_IN_DB), "links": links})
    finally:
        restart()
    assert callsign(RPT_IN_DB) != RPT_CS
    assert row["rdac_callsign"] == RPT_CS and row["callsign"] == RPT_CS, row
    assert [x["callsign"].strip() for x in links] == [RPT_CS], links


# ---------------------------------------------------------------- voice

@pytest.mark.needs_ambe
def test_repeater_to_hotspot():
    """A 3 s call from the repeater on TG 9001, TS1 reaches a hotspot on TG 9001 with the radio's
    ID, through tcd on module A: the floor of test_dmr.py's DMR -> DMR on A."""
    r = rpt()
    pcm = fixture(3)
    frames = encode_pcm(pcm)
    with hotspot(HOTSPOT, "A") as hs:
        hs.start_capture()
        r.send_call(SRC_A, 9001, 1, frames)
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
    time.sleep(HOLD)


@pytest.mark.needs_ambe
def test_hotspot_to_repeater_paced():
    """A hotspot call on TG 9002 reaches the repeater on TS2 paced as a repeater wants it: the
    header first, the first voice burst at least 170 ms after it (the start buffer), the
    terminator last; the median gap between voice bursts 60 +- 5 ms, none over 130 ms. The
    talker alias of the embedded LC is the hotspot's callsign (urfd's alias: callsign and name),
    and a radio joining late gets the voice LC from a superframe in the middle."""
    r = rpt()
    # 5 s: urfd's alias (4 blocks in every other superframe) is complete after 8 superframes
    pcm = fixture(5)
    with hotspot(HOTSPOT, "B") as hs:
        r.clear()
        hs.send_pcm(pcm)
        calls = r.calls_received(timeout=10, quiet=1.0)
        mine = [c for c in calls if c.src == HOTSPOT and c.ts == 2]
        c = max(mine, key=lambda c: len(c.frames)) if mine else None
        g = gaps_ms(c) if c else []
        q = audio.quality(pcm, call_pcm(c), label="hotspot_to_repeater") if c else {}
        save("hotspot_to_repeater_paced", {"calls": [call_summary(x) for x in calls], "gaps_ms": g, "quality": q},
             call_pcm(c))
        wait_playback(5)
    assert c is not None, [call_summary(x) for x in calls]
    assert c.dst == 9002 and not c.private, call_summary(c)
    assert c.header and c.term and c.slots[0] == SLOT_HEADER and c.slots[-1] == SLOT_TERM, call_summary(c)
    assert c.arrivals[0] - c.t_head >= 0.170, call_summary(c)
    assert len(c.arrivals) >= 78, call_summary(c)
    assert abs(statistics.median(g) - 60.0) <= 5.0, g
    assert max(g) <= 130.0, g
    assert c.talker_alias is not None and c.talker_alias.split()[0] == callsign(HOTSPOT), call_summary(c)
    last_sf = (len(c.arrivals) - 1) // 6
    middle = [x for x in c.emb_voice_lcs if 0 < x[0] < last_sf and x[1:] == (HOTSPOT, 9002)]
    assert middle, call_summary(c)
    assert q.get("ok") and q["coverage"] > 0.9, q


@pytest.mark.needs_ambe
def test_repeater_alias_reaches_hotspot():
    """A radio's talker alias in the embedded LC of the repeater's call reaches a hotspot: the
    radio has its dmrid.dat callsign, its alias N0CALL, and the hotspot gets N0CALL."""
    r = rpt()
    pcm = fixture(3)
    with hotspot(HOTSPOT, "A") as hs:
        hs.start_capture()
        r.send_call(RADIO_KNOWN, 9001, 1, encode_pcm(pcm), alias="N0CALL")
        hs.wait_quiet(1.5, timeout=15)
        cap = hs.stop_capture()
    s = longest(cap)
    save("repeater_alias_reaches_hotspot", {"summary": cap.summary()})
    assert s is not None, cap.summary()
    assert s.meta["src_id"] == RADIO_KNOWN, s.meta
    assert s.meta.get("talker_alias") == "N0CALL" and s.meta.get("talker_alias_complete"), s.meta
    time.sleep(HOLD)


@pytest.mark.needs_ambe
def test_dstar_to_repeater():
    """A DExtra call on module A reaches the repeater on TS1, TG 9001, through tcd; the D-Star
    caller has no DMR ID, so it goes out with [Hytera] FallbackDmrId."""
    r = rpt()
    pcm = fixture(3)
    with dextra("A") as dx:
        r.clear()
        dx.send_pcm(pcm)
        calls = r.calls_received(timeout=10, quiet=1.5)
    c = max(calls, key=lambda c: len(c.frames)) if calls else None
    q = audio.quality(pcm, call_pcm(c), label="dstar_to_repeater") if c else {}
    floor = floors.get("dstar_dmr_tandem")
    save("dstar_to_repeater", {"calls": [call_summary(x) for x in calls], "quality": q, "pesq_floor": floor},
         call_pcm(c))
    assert c is not None
    assert c.ts == 1 and c.dst == 9001 and c.src == SRC_A, call_summary(c)
    assert c.header and c.term
    assert q.get("ok") and q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q
    time.sleep(HOLD)


@pytest.mark.needs_ambe
def test_repeater_to_dstar():
    """A call from the repeater on TG 9001, TS1 reaches a DExtra listener linked to module A,
    through tcd: the floor of the DMR <-> D-Star tandem."""
    r = rpt()
    pcm = fixture(3)
    with dextra("A") as dx:
        dx.start_capture()
        r.send_call(SRC_A, 9001, 1, encode_pcm(pcm))
        dx.wait_quiet(1.5, timeout=15)
        cap = dx.stop_capture()
    s = longest(cap)
    q = audio.quality(pcm, cap.pcm(), label="repeater_to_dstar")
    floor = floors.get("dstar_dmr_tandem")
    save("repeater_to_dstar", {"summary": cap.summary(), "quality": q, "pesq_floor": floor}, cap.pcm())
    assert s is not None and s.ended, cap.summary()
    assert q.get("ok") and q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q
    time.sleep(HOLD)


@pytest.mark.needs_ambe
def test_repeater_call_without_terminator():
    """A repeater call whose terminator never comes ends through urfd's stream timeout: the
    hotspot gets the end of the stream, last heard shows the radio on module A from the Hytera
    protocol, and the module takes the next call."""
    r = rpt()
    pcm = fixture(3)
    with hotspot(HOTSPOT, "A") as hs:
        hs.start_capture()
        t0 = time.time()
        r.send_call(RADIO_KNOWN, 9001, 1, encode_pcm(pcm), term=False)
        hs.wait_quiet(1.5, timeout=15)
        cap = hs.stop_capture()
        time.sleep(HOLD)
        # the module is free again: the next call gets through
        hs.start_capture()
        r.send_call(SRC_A, 9001, 1, encode_pcm(fixture(1)))
        hs.wait_quiet(1.5, timeout=10)
        cap2 = hs.stop_capture()
    lh = last_heard_list(HOST)
    mine = [e for e in lh if e.get("callsign", "").strip() == callsign(RADIO_KNOWN)]
    s = longest(cap)
    save("repeater_call_without_terminator", {"summary": cap.summary(), "next": cap2.summary(),
                                              "last_heard": mine[:1], "t0": t0})
    assert s is not None and s.meta["src_id"] == RADIO_KNOWN, cap.summary()
    assert s.ended, cap.summary()
    assert longest(cap2) is not None and longest(cap2).meta["src_id"] == SRC_A, cap2.summary()
    assert mine, lh[:3]
    e = mine[0]
    assert e.get("on_module") == "A" and e.get("protocol") == "Hytera", e
    assert e.get("via_node", "").strip() == RPT_CS, e
    time.sleep(HOLD)


@pytest.mark.needs_ambe
def test_playback_repeater():
    """The playback repeater (its own Hytera code path from a container) records a hotspot call
    on TG 9002 and plays it back through urfd, and the hotspot hears its own call again."""
    rpt()
    pcm = fixture(3)
    with hotspot(HOTSPOT, "B") as hs:
        hs.start_capture()
        info = hs.send_pcm(pcm)
        t_end = time.monotonic()
        time.sleep(PLAYBACK_PAUSE + 1.0)
        hs.wait_quiet(2.0, timeout=20)
        cap = hs.stop_capture()
    s = longest(cap)
    q = audio.quality(pcm, cap.pcm(), label="playback_repeater")
    floor = floors.get("dmr_echo")
    log = [l for l in read_log("hytera-sim.log").splitlines() if "Playing back" in l][-4:]
    save("playback_repeater", {"summary": cap.summary(), "quality": q, "pesq_floor": floor,
                               "sent_frames": len(info["sent_frames"]),
                               "delay_s": round(s.t_start - t_end, 2) if s else None, "sim_log": log}, cap.pcm())
    assert s is not None, cap.summary()
    assert s.meta["src_id"] == HOTSPOT and s.meta["dst_id"] == 9002 and s.ended, s.meta
    assert s.t_start - t_end >= PLAYBACK_PAUSE - 0.5
    assert len(s.frames) >= len(info["sent_frames"]) - 12, cap.summary()
    assert q.get("ok") and q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q
    assert any("Playing back transmission from subscriber: %d" % HOTSPOT in l for l in log), log
    time.sleep(HOLD)


def test_live_rssi():
    """During a repeater call the repeater's D6 call state event makes the master poll RSSI over
    RDAC; the replies (TS1 at the idle -200 dBm, TS2 at -71 dBm) show in the admin's status."""
    r = rpt()
    talk = threading.Thread(target=r.send_call, args=(SRC_A, 9001, 1, [SILENCE72] * 120))
    talk.start()
    time.sleep(0.5)
    r.rssi(-200, -71)
    t0 = time.monotonic()
    row = wait_for(lambda: (lambda x: x if x and x["rssi_ts2"] == "-71 dBm" else None)(rows().get(RPT)), 2.0, 0.1)
    took = time.monotonic() - t0
    talk.join()
    save("live_rssi", {"row": row, "seconds": round(took, 2), "polls": r.rssi_polls})
    assert row, rows().get(RPT)
    assert row["rssi_ts1"] == "", row
    assert r.rssi_polls >= 1
    time.sleep(HOLD)


def test_radio_gps_last_heard():
    """A radio's GPS Info LC in the embedded LC of a repeater's call (in every other superframe)
    reaches urfd-a's last heard as a locator: urfd reads it (ReadsDmrGps), as from a hotspot."""
    r = rpt()
    cs = callsign(RADIO_GPS)
    r.send_call(RADIO_GPS, 9001, 1, [SILENCE72] * 150, gps_lc=gps_info_lc(*GPS))
    time.sleep(HOLD)

    def entry():
        for e in last_heard_list(HOST):
            if e.get("callsign", "").strip() == cs and e.get("locator"):
                return e
        return None
    e = wait_for(entry, 10.0, 0.5)
    save("radio_gps_last_heard", {"callsign": cs, "last_heard": e})
    assert e and e.get("locator") == GPS_LOCATOR, e


def test_dial_a_tg_private_call():
    """A private call (Hytera's private marker 0x00) from the repeater to TG 9003 makes module C
    its TS2 dynamic module, as a group call on 9003 does (Dial-a-TG); the other repeater keeps
    its slots."""
    r = rpt()
    link(r, 9003, 2, private=True)
    rs = rows()
    save("dial_a_tg_private_call", {"rows": {k: rs.get(k) for k in (RPT, PLAYBACK)},
                                    "log": [l for l in urfd_log().splitlines() if "9003" in l][-6:]})
    link(r, 4000, 2, private=True)
    assert rs[RPT]["ts2"] == "BC", rs[RPT]
    assert rs[RPT]["ts1"] == "A", rs[RPT]
    assert rs[PLAYBACK]["ts2"] == "B", rs[PLAYBACK]


def test_tg4000_and_dynamic():
    """A group call on TG 9003 makes module C the TS2 dynamic module; a private call to 4000
    drops it, the static module B stays."""
    r = rpt()
    link(r, 9003, 2)
    before = rows()[RPT]
    link(r, 4000, 2, private=True)
    after = rows()[RPT]
    save("tg4000_and_dynamic", {"after_9003": before, "after_4000": after})
    assert before["ts2"] == "BC", before
    assert after["ts2"] == "B" and after["ts1"] == "A", after


@pytest.mark.needs_ambe
def test_parrot():
    """TG 9990 is the echo module Z: a call from the repeater comes back to it once it ended."""
    r = rpt()
    pcm = fixture(4)
    r.clear()
    r.send_call(SRC_A, 9990, 2, encode_pcm(pcm))
    t_end = time.monotonic()
    time.sleep(2.0)
    calls = r.calls_received(timeout=25, quiet=2.0)
    mine = [c for c in calls if c.dst == 9990]
    c = max(mine, key=lambda c: len(c.frames)) if mine else None
    q = audio.quality(pcm, call_pcm(c), label="parrot") if c else {}
    floor = floors.get("dmr_echo")
    save("parrot", {"calls": [call_summary(x) for x in calls], "quality": q, "pesq_floor": floor,
                    "delay_s": round(c.t_start - t_end, 2) if c else None}, call_pcm(c))
    link(r, 4000, 2, private=True)
    assert c is not None, [call_summary(x) for x in calls]
    assert c.ts == 2 and c.t_start > t_end, call_summary(c)
    assert c.header and c.term
    assert q.get("ok") and q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= floor, q


def test_data_opens_no_stream():
    """A captured SMS (RYSEN's sms_private_hello_ts1.hex: CSBK preamble, data header, 1/2 rate
    blocks), here to a group, which its header does not name, goes nowhere: last heard stays as
    it was and a hotspot on TG 9001 gets nothing."""
    r = rpt()
    sms = [bytes(p[:MEDIA_CALL_TYPE_OFFSET]) + bytes([CALL_GROUP]) + bytes(p[MEDIA_CALL_TYPE_OFFSET + 1:])
           for p in load_hex("sms_private_hello_ts1.hex")]
    time.sleep(HOLD)
    before = last_heard_list(HOST)[:1]
    with hotspot(HOTSPOT2, "A") as hs:
        hs.start_capture()
        r.send_raw(sms)
        time.sleep(HOLD + 0.5)
        cap = hs.stop_capture()
        data = hs.data_packets(1) + hs.data_packets(2)
    after = last_heard_list(HOST)[:1]
    save("data_opens_no_stream", {"before": before, "after": after, "hotspot": cap.summary(), "packets": len(sms)})
    assert after == before, (before, after)
    assert not cap.streams and not data, (cap.summary(), data)


@pytest.mark.needs_ambe
def test_dstar_not_on_untranscoded_module():
    """On a module without transcoding (D) a D-Star stream cannot become DMR: it does not reach
    the repeater linked there (urfd routes by the plugin's codec, GetCodec), while a hotspot's
    DMR call on D does."""
    r = rpt()
    pcm = fixture(2)
    assert reload_urfd("[Hytera]\nTG9004 = D,TS1\n"), "run_hytera.sh did not reload urfd-a"
    try:
        time.sleep(1.0)
        link(r, 9004, 1)
        linked = rows()[RPT]
        with dextra("D") as dx:
            r.clear()
            dx.send_pcm(pcm)
            dstar = r.calls_received(timeout=4, quiet=1.5)
        time.sleep(HOLD)
        with hotspot(HOTSPOT2, "D") as hs:
            r.clear()
            hs.send_pcm(pcm)
            dmr = r.calls_received(timeout=8, quiet=1.5)
        save("dstar_not_on_untranscoded_module", {"row": linked, "dstar": [call_summary(x) for x in dstar],
                                                  "dmr": [call_summary(x) for x in dmr]})
    finally:
        link(r, 4000, 1, private=True)
        reload_urfd("[Hytera]\nTG9004 = -\n")
        time.sleep(1.0)
    assert "D" in linked["ts1"], linked
    assert not [c for c in dstar if c.frames or c.header], [call_summary(x) for x in dstar]
    got = [c for c in dmr if c.src == HOTSPOT2 and c.frames]
    assert got and got[0].ts == 1 and got[0].dst == 9004, [call_summary(x) for x in dmr]


@pytest.mark.needs_ambe
def test_lost_terminator_colour_code():
    """A hotspot call whose terminator is lost still ends on the repeater with a terminator (urfd's,
    at its stream timeout; the plugin's own, BptcBuildBurst, when the DMRDs stop without it). Its
    slot type and the header's carry colour code 1: the repeater's, learned from what it sent
    (the captured repeater, normal_ts1.hex: header and terminator both CC 1), or the default of
    [Hytera] ColourCode; the simulated repeater checks no colour code, the test does."""
    r = rpt()
    cap_cc = {int.from_bytes(p[18:20], "big"): parse_data_burst(payload_to_burst(p[26:60]))[2]
              for p in load_hex("normal_ts1.hex") if p[18:20] in (b"\x11\x11", b"\x22\x22")}
    pcm = fixture(2)
    with hotspot(HOTSPOT, "A") as hs:
        r.clear()
        hs.send_pcm(pcm, terminator=False)
        calls = r.calls_received(timeout=10, quiet=1.5)
    mine = [c for c in calls if c.src == HOTSPOT and c.ts == 1]
    c = max(mine, key=lambda c: len(c.frames)) if mine else None
    save("lost_terminator_colour_code", {"calls": [call_summary(x) for x in calls], "capture_cc": cap_cc})
    assert cap_cc == {SLOT_HEADER: 1, SLOT_TERM: 1}, cap_cc
    assert c is not None and c.header and c.term, [call_summary(x) for x in calls]
    assert c.head_cc == 1 and c.term_cc == 1, call_summary(c)
    assert c.term_lc.get("src") == HOTSPOT and c.term_lc.get("dst") == 9001, call_summary(c)
    time.sleep(HOLD)


@pytest.mark.needs_ambe
def test_keepalive_timeout_drops_repeater():
    """The repeater goes silent (no 00 on DMR and RDAC, no P2P ping): the master removes it
    KeepaliveTimeout (10 s) after its last packet, the admin's list and status drop it, and its
    urfd client is gone. It registers again afterwards."""
    r = rpt()
    links_before = [x for x in ws_links() if x.get("callsign", "").strip() == RPT_CS]
    try:
        r.stop_keepalives()
        t_last = r.last_ka
        t_gone = None
        while time.monotonic() - t_last < KEEPALIVE_TIMEOUT + 5:
            if RPT not in rows():
                t_gone = time.monotonic()
                break
            time.sleep(0.25)
        st = admin().cmd("status")
        links = [x for x in ws_links() if x.get("callsign", "").strip() == RPT_CS]
        removed = [l for l in urfd_log().splitlines() if f"repeater {RPT} removed" in l]
        res = {"gone_after_s": round(t_gone - t_last, 2) if t_gone else None,
               "status_hytera_repeaters": [x.get("id") for x in st.get("hytera_repeaters", [])],
               "links_before": links_before, "links": links, "log": removed[-3:]}
        save("keepalive_timeout_drops_repeater", res)
    finally:
        restart()
    assert links_before and links_before[0].get("protocol"), links_before
    assert t_gone is not None, res
    assert t_gone - t_last <= KEEPALIVE_TIMEOUT + 3, res
    assert RPT not in res["status_hytera_repeaters"], res
    assert not links, res
    assert any("(timeout)" in l for l in removed), res
    assert PLAYBACK in res["status_hytera_repeaters"], res


@pytest.mark.needs_ambe
def test_reload_keeps_sessions():
    """SIGHUP with one more TG (9004 = D on TS1): the repeaters stay registered (the same
    sessions, the playback repeater too) and a call on the new TG reaches module D."""
    r = rpt()
    pcm = fixture(2)
    frames = encode_pcm(pcm)
    res = {}
    with hotspot(HOTSPOT2, "D") as hs:
        before = rows()
        log0 = len(urfd_log().splitlines())
        # TG 9004 is not mapped yet: not on module D
        hs.start_capture()
        r.send_call(SRC_A, 9004, 1, frames)
        hs.wait_quiet(1.5, timeout=10)
        cap0 = hs.stop_capture()
        time.sleep(HOLD)
        try:
            assert reload_urfd("[Hytera]\nTG9004 = D,TS1\n"), "run_hytera.sh did not reload urfd-a"
            time.sleep(1.0)
            after = rows()
            during = [l for l in urfd_log().splitlines()[log0:] if " registered from " in l or " removed (" in l]
            tgs = admin().cmd("tg_list", protocol="hytera") or {}
            hs.start_capture()
            r.send_call(SRC_A, 9004, 1, frames)
            hs.wait_quiet(1.5, timeout=10)
            cap = hs.stop_capture()
        finally:
            link(r, 4000, 1, private=True)
            reload_urfd("[Hytera]\nTG9004 = -\n")
            time.sleep(1.0)
        s = longest(cap)
        q = audio.quality(pcm, cap.pcm(), label="reload_new_tg")
        res = {"before": {k: before[k].get("since") for k in before}, "after": {k: after[k].get("since") for k in after},
               "tg_9004": [m for m in tgs.get("mappings", []) if m.get("tg") == 9004],
               "before_reload": cap0.summary(), "after_reload": cap.summary(), "quality": q,
               "log_during_reload": during}
        save("reload_keeps_sessions", res, cap.pcm())
    assert not [x for x in cap0.streams if x.frames], res
    for rid in (RPT, PLAYBACK):
        assert rid in before and rid in after, res
        # the same session: its registration time (whole seconds, computed from the steady clock
        # on each call, so it may move by one) and no new registration or removal in urfd's log
        assert abs(after[rid]["since"] - before[rid]["since"]) <= 1, res
    assert not res["log_during_reload"], res
    assert res["tg_9004"] and res["tg_9004"][0]["module"] == "D", res
    assert s is not None and s.meta["src_id"] == SRC_A, res
    assert q.get("ok") and q["coverage"] > 0.9, q
    assert q["pesq"] is not None and q["pesq"] >= loopback_pesq(pcm) - 0.1, q


# ---------------------------------------------------------------- colour code

def sent_colour_codes(c):
    """The colour codes of a call the repeater got: header and terminator slot types, the EMBs of
    bursts B..F, the media field at offset 20 of every packet but the terminator (which keeps
    RYSEN's zeros)."""
    fields = {x.hex() for x in (p[20:22] for p in c.raw) if x != b"\x00\x00"}
    return {"head": c.head_cc, "term": c.term_cc, "emb": sorted(c.emb_ccs), "field": sorted(fields)}


@pytest.mark.needs_ambe
def test_colour_code_learned():
    """[Hytera] ColourCode = 2 and the repeater on colour code 3 (the simulator encodes 3 into its
    capture templates and bursts). Before it has transmitted, a hotspot call reaches it on the
    configured 2: header and terminator slot types, the EMBs of bursts B..F, the media field at
    offset 20; the admin lists colour code 2 from "default". After one call of its own the master
    has learned 3 (logged once), lists it as "learned", and the next hotspot call reaches it on 3."""
    pcm = fixture(2)
    frames = encode_pcm(pcm)
    res = {}
    assert reload_urfd("[Hytera]\nColourCode = 2\n"), "run_hytera.sh did not reload urfd-a"
    try:
        time.sleep(1.0)
        r = restart(cc=3)
        log0 = len(urfd_log().splitlines())
        row_before = rows().get(RPT)
        with hotspot(HOTSPOT, "A") as hs:
            r.clear()
            hs.send_pcm(pcm)
            before = r.calls_received(timeout=10, quiet=1.5)
            time.sleep(HOLD)
            r.send_call(SRC_A, 9001, 1, frames)
            time.sleep(HOLD)
            row_after = rows().get(RPT)
            r.clear()
            hs.send_pcm(pcm)
            after = r.calls_received(timeout=10, quiet=1.5)
        learned = [l for l in urfd_log().splitlines()[log0:] if f"repeater {RPT} is on colour code" in l]
        mine_before = [c for c in before if c.src == HOTSPOT and c.frames]
        mine_after = [c for c in after if c.src == HOTSPOT and c.frames]
        res = {"row_before": row_before, "row_after": row_after, "log": learned,
               "before": [call_summary(c) | {"cc": sent_colour_codes(c)} for c in before],
               "after": [call_summary(c) | {"cc": sent_colour_codes(c)} for c in after]}
        save("colour_code_learned", res)
    finally:
        reload_urfd("[Hytera]\nColourCode = -\n")
        time.sleep(1.0)
        restart()
    assert row_before and row_before["colour_code"] == 2 and row_before["colour_code_source"] == "default", res
    assert mine_before and mine_before[0].header and mine_before[0].term, res
    assert sent_colour_codes(mine_before[0]) == {"head": 2, "term": 2, "emb": [2], "field": ["2222"]}, res
    assert row_after and row_after["colour_code"] == 3 and row_after["colour_code_source"] == "learned", res
    assert len(learned) == 1 and "colour code 3" in learned[0], res
    assert mine_after and mine_after[0].header and mine_after[0].term, res
    assert sent_colour_codes(mine_after[0]) == {"head": 3, "term": 3, "emb": [3], "field": ["3333"]}, res


# ---------------------------------------------------------------- HMTP (last: it changes the identities)

# ---------------------------------------------------------------- private calls ([Private], clients/private_watch.py)

@pytest.fixture(scope="module")
def speech():
    """4 s, whole bursts"""
    pcm = fixture(4)
    pcm = pcm[: len(pcm) - len(pcm) % (3 * audio.FRAME)]
    return pcm, encode_pcm(pcm)


@pytest.mark.needs_ambe
def test_private_there_and_back(speech):
    p = rpt()
    with hotspot(HOTSPOT, "A") as a, hotspot(HOTSPOT2, "A") as b:
        time.sleep(HOLD)
        private.there_and_back(HOST, p, "Hytera", a, b, speech[1])


@pytest.mark.needs_ambe
def test_private_both_slots(speech):
    p = rpt()
    with hotspot(HOTSPOT, "A") as a, hotspot(HOTSPOT2, "A") as b:
        private.both_slots(HOST, p, "Hytera", a, b, speech[1])


@pytest.mark.needs_ambe
def test_private_across_slots(speech):
    p = rpt()
    private.across_slots(HOST, p, "Hytera", speech[1])


@pytest.mark.needs_ambe
def test_private_refused(speech):
    p = rpt()
    with hotspot(HOTSPOT, "C") as a, hotspot(HOTSPOT2, "A") as b:
        private.refused(HOST, p, "Hytera", a, b, speech[1])


@pytest.mark.needs_ambe
def test_private_m17(speech):
    p = rpt()
    private.with_m17(HOST, p, "Hytera", speech[1], speech[0])


@pytest.mark.needs_ambe
def test_private_repeater_gone(speech):
    p = rpt()
    try:
        with hotspot(HOTSPOT, "A") as a:
            private.cut_when_gone(HOST, p, "Hytera", a, speech[1],
                                  lambda: admin().cmd("hytera_drop", id=RPT))
    finally:
        restart()


@pytest.mark.needs_ambe
def test_private_to_ipsc_repeater(speech):
    """X at the Hytera repeater and a radio at a Motorola one call each other. Not Y: with a conversation of the
    tests before this, urfd keeps to the place it had"""
    frames, x, y = speech[1], private.X, HOTSPOT2
    p = rpt()
    m = IpscPeer(HOST, 56002, 123457, "0123456789ABCDEF")
    try:
        assert m.register()
        time.sleep(0.5)
        private.heard(p, (x, 1))
        private.heard(m, (y, 2))
        with private.Watch(HOST) as w:
            p.send_call(x, y, 1, frames, private=True)
            time.sleep(0.5)
            m.send_call(y, x, 2, frames, private=True)
            to_m, to_p = m.calls_received(timeout=10), p.calls_received(timeout=10)
            w.calls((x, y, "Hytera", "IPSC"), (y, x, "IPSC", "Hytera"))
        assert len(to_m) == len(to_p) == 1, (to_m, to_p)
        private.assert_repeater_call(to_m[0], x, y, 2, len(frames))
        private.assert_repeater_call(to_p[0], y, x, 1, len(frames))
    finally:
        m.deregister()
        m.close()


@pytest.mark.needs_ambe
def test_private_off(speech):
    p = rpt()
    with hotspot(HOTSPOT, "A") as a:
        private.switched_off(HOST, p, reload_urfd, a, speech[1], "data dropped: slot 0x")


def test_private_messages():
    p = rpt()
    with hotspot(HOTSPOT, "A") as a, hotspot(HOTSPOT2, "A") as b:
        private.heard(p, (private.X, 1))
        private.messages(HOST, p, "Hytera", a, b)


def test_private_messages_both_slots():
    p = rpt()
    with hotspot(HOTSPOT, "A") as a, hotspot(HOTSPOT2, "A") as b:
        private.messages_both_slots(HOST, p, "Hytera", a, b)


@pytest.mark.needs_ambe
def test_private_message_then_call(speech):
    p = rpt()
    with hotspot(HOTSPOT, "A") as a:
        private.message_then_call(HOST, p, "Hytera", a, speech[1])


def test_group_texts():
    """also to a Motorola repeater"""
    p, m = rpt(), IpscPeer(HOST, 56002, 123457, "0123456789ABCDEF")
    try:
        assert m.register(), "the IPSC peer is not registered"
        with hotspot(HOTSPOT, "A") as a, hotspot(HOTSPOT2, "C") as b:
            private.group_texts(HOST, p, "Hytera", a, b, m)
    finally:
        m.deregister(1.0)
        m.close()


def test_configured_callsign():
    """before the RDAC callsign"""
    rpt()
    private.configured_callsign(reload_urfd, "Hytera", RPT, lambda: rows()[RPT], urfd_log)
    assert rows()[RPT]["callsign"] == RPT_CS


def test_private_messages_m17():
    private.texts_with_m17(HOST, rpt(), "Hytera")


def test_services_and_positions():
    private.services_and_positions(HOST, rpt(), "Hytera", reload_urfd)


def test_access():
    p = rpt()
    with hotspot(HOTSPOT, "A") as a, hotspot(HOTSPOT2, "B") as b:
        private.access(HOST, p, reload_urfd, a, b, [SILENCE72] * 60)


def test_private_message_to_ipsc_repeater():
    """X at the Hytera repeater and a radio at a Motorola one write to each other, every preamble goes along"""
    x, y = private.X, HOTSPOT2
    p = rpt()
    m = IpscPeer(HOST, 56002, 123457, "0123456789ABCDEF")
    try:
        assert m.register()
        time.sleep(0.5)
        private.heard(p, (x, 1))
        private.heard(m, (y, 2))
        there, back = private.message(x, y, 5, "3/4"), private.message(y, x)
        with private.Watch(HOST) as w:
            p.send_data(x, y, 1, there)
            time.sleep(HOLD)
            private.assert_message(m.data_packets(2), x, y, there, paced=True)
            m.send_data(y, x, 2, back)
            time.sleep(HOLD)
            private.assert_message(p.data_packets(1), y, x, back, paced=True)
            w.messages((x, y, "Hytera", "IPSC", ", data, 5 blocks, delivered"), (y, x, "IPSC", "Hytera", ", data, 4 blocks, delivered"))
    finally:
        m.deregister()
        m.close()


@pytest.mark.needs_ambe
def test_hmtp_repeater():
    """An HR1065 without RDAC: its registration carries no ID, so an Identity line with HMTP names
    it (123457 at the runner's IP). It is listed in HMTP mode under the callsign of the ID
    database or its fallback; its call on TG 9001 (HMTP on the P2P port) reaches a hotspot on TG
    9001 and a DExtra listener on module A; that call made 9001 its dynamic TG, and a hotspot
    call on 9001 reaches it as 76 byte HMTP packets on its P2P socket. Private messages go both ways too."""
    global _rpt
    if _rpt is not None:
        _rpt.close()
        _rpt = None
    pcm = fixture(3)
    frames = encode_pcm(pcm)
    res = {}
    assert reload_urfd(f"[Hytera]\nIdentity{HMTP_ID} = {RUNNER_IP},HMTP\n"), "run_hytera.sh did not reload urfd-a"
    try:
        time.sleep(1.0)
        r = _rpt = start_repeater(repeater_id=HMTP_ID, callsign="", hmtp=True, rdac=False)
        row = rows().get(HMTP_ID)
        with hotspot(HOTSPOT, "A") as hs, dextra("A") as dx:
            hs.start_capture()
            dx.start_capture()
            r.send_call(SRC_A, 9001, 1, frames)
            hs.wait_quiet(1.5, timeout=15)
            dx.wait_quiet(1.5, timeout=5)
            cap, dcap = hs.stop_capture(), dx.stop_capture()
            time.sleep(HOLD)
            linked = rows().get(HMTP_ID)
            r.clear()
            hs.send_pcm(pcm)
            calls = r.calls_received(timeout=10, quiet=1.5)
            # private messages take the same way
            time.sleep(HOLD)
            with hotspot(HOTSPOT2, "A") as other:
                private.messages(HOST, r, "Hytera", hs, other)
        s, ds = longest(cap), longest(dcap)
        q = audio.quality(pcm, cap.pcm(), label="hmtp_to_hotspot")
        dq = audio.quality(pcm, dcap.pcm(), label="hmtp_to_dstar")
        mine = [c for c in calls if c.src == HOTSPOT and c.frames]
        res = {"row": row, "linked": linked, "to_hotspot": cap.summary(), "to_dstar": dcap.summary(),
               "quality": q, "dstar_quality": dq, "from_hotspot": [call_summary(x) for x in calls]}
        save("hmtp_repeater", res)
    finally:
        reload_urfd(f"[Hytera]\nIdentity{HMTP_ID} = -\n")
        time.sleep(1.0)
    assert row and row["mode"] == "HMTP", row
    assert row["callsign"] == (callsign(HMTP_ID) if HMTP_ID in DMRID else "R123457"), row
    assert row["rdac_callsign"] == "" and row["ip"] == RUNNER_IP, row
    assert s is not None and s.meta["src_id"] == SRC_A and s.meta["dst_id"] == 9001 and s.ended, cap.summary()
    assert q.get("ok") and q["coverage"] > 0.9 and q["pesq"] >= loopback_pesq(pcm) - floors.get("dmr_loopback_margin"), q
    assert ds is not None and ds.ended, dcap.summary()
    assert dq.get("ok") and dq["coverage"] > 0.9 and dq["pesq"] >= floors.get("dstar_dmr_tandem"), dq
    assert linked and linked["ts1"] == "A", linked
    assert mine and mine[0].ts == 1 and mine[0].dst == 9001 and mine[0].header and mine[0].term, res
    assert set(mine[0].lengths) == {76}, res
