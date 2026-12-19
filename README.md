# urfd repeater plugin

**English** | [Deutsch](README.de.md)

An urfd plugin that connects Motorola IPSC repeaters (IP Site Connect, e.g.
MOTOTRBO XPR/SLR/DR repeaters) directly to the reflector, and later Hytera IP
Multi-Site repeaters. urfd is the IPSC master; each repeater registers with it
as a peer. A repeater's time slots work like the slots of an MMDVM hotspot on
urfd's `[MMDVM]`: a talkgroup is a module, a slot carries the modules of its
static TGs and the one it keyed up on last.

The plugin is loaded as `ipsc.so`, its settings are the section `[IPSC]` of
`urfd.ini`.

**Requirement**: urfd-ng 4.48.2 or later. The plugin fits only the urfd it was
built against (version, build options and class layouts are checked at load
time), so rebuild it with every urfd update.

## Build and install

Clone this repository into `plugins/repeater/` of the urfd-ng checkout:

```sh
git clone <this repository> plugins/repeater
```

- **Docker**: the image builds every `plugins/<name>/` with urfd and puts
  `ipsc.so` into `/usr/local/lib/urfd/`.
- **Natively**: `make plugins` in `reflector/` builds it, `sudo make
  plugins-install` copies it. By hand from here: `make
  URFD=/path/to/urfd-ng/reflector` and `sudo make install` (`URFD=` defaults to
  `../../reflector`, which needs its `urfd.mk`: `reflector/build.sh` copies it
  from `config/urfd.mk`).
- **Tests**: `make check` runs the host tests of the protocol code. It needs no
  urfd, only OpenSSL's libcrypto (`CHECK_CFLAGS=` / `CHECK_LIBS=` where
  pkg-config does not find it).
- The target is Linux with GCC, as for urfd. On macOS, clang rejects the
  `-MMD -MD` flags under `-Werror` and finds no `nlohmann/json.hpp` by itself;
  the objects compile with `CXX="c++ -Wno-unused-command-line-argument
  -I<directory with nlohmann/json.hpp>"`. The macOS linker does not link
  `ipsc.so`, as it refuses the urfd symbols that stay open; that is expected.

Then load it in `urfd.ini`:

```ini
[Plugins]
Load = /usr/local/lib/urfd/ipsc.so
```

## Repeater setup (CPS)

urfd takes the place of the IPSC master. In an existing IPSC network the master
repeater becomes a peer too, and every site points at urfd. In the CPS of each
repeater (network settings, IP Site Connect):

- **Link type**: Peer
- **Master IP**: the public IPv4 address of urfd
- **Master UDP port**: `Port` of `[IPSC]` (56002); open it in the firewall for UDP
- **Peer UDP port**: the repeater's own port, e.g. 56002 as well
- **Authentication**: on, with the key of `AuthKey` (up to 40 hex digits)
- **Repeater ID**: its own DMR ID; `AllowedIds` can list the IDs urfd takes

## Configuration (urfd.ini)

```ini
[IPSC]
Enable = true
Port = 56002
MasterId = 123000                  # the DMR ID of the master (urfd), not one of a repeater
AuthKey = 0123456789abcdef         # the repeaters' IPSC authentication key
AllowedIds = 123456                # empty: every repeater
TGs = auto                         # every module with [Modules] TG<M>, on TS2
TG9001 = A,TS1
Repeater123456 = TS1=9001;TS2=9002 # the static TGs of repeater 123456
```

The keys are stored as `ipsc<Key>` in urfd's configuration.

| Key | Default | Meaning |
|---|---|---|
| `Enable` | false | starts the protocol |
| `Port` | 56002 | UDP port of the master, 1024–65535; a change needs a restart |
| `MasterId` | none | the master's DMR ID, 1–4294967295; required when enabled |
| `AuthKey` | none | the IPSC authentication key, hex, up to 40 digits (filled with zeros on the left). Empty: no authentication |
| `RequireAuth` | true | without `AuthKey` urfd refuses to start, as `[MMDVM]` refuses to start insecurely; `RequireAuth = false` lets repeaters in without authentication: any host can register as a repeater (up to `MaxRepeaters`, crowding out real ones) and inject or receive traffic; use `AllowedIps`/`AllowedIds` if you must run without a key. IPSC has no nonce, so captured signed packets can be replayed even with a key |
| `AllowedIds` | empty = all | comma list of the repeater IDs that may register |
| `AllowedIps` | empty = all | comma list of the IPv4 addresses repeaters may register from |
| `KeepaliveTimeout` | 60 | seconds without a packet before a repeater is removed, 10–600 |
| `MaxRepeaters` | 64 | repeaters registered at once, 1–1024 |
| `TsPreferCallInfo` | false | the time slot of a voice burst from the call info byte instead of the burst type (for links that mix them up) |
| `TalkerAlias` | true | the talker alias in the embedded LC to the repeaters |
| `DynamicTimeout` | 5 | minutes a slot keeps the module it keyed up on, 0 = no timeout, as `[MMDVM]` (0–1440) |
| `FallbackDmrId` | 0 | the DMR ID for callers from other modes without one, as `[MMDVM]`; 0 drops them |
| `TG<n> = <M>[,TS1\|TS2]` | | the TG map, as `[MMDVM]`: TG `<n>` is module `<M>` on that slot (TS2 if none is given) |
| `TGs = auto[,TS1\|TS2]` | | every module with a talkgroup (`[Modules] TG<M>`) gets it as its TG, on TS2 unless named; a `TG` line of the module or of the number wins |
| `Repeater<id> = TS1=<tg>[,<tg>];TS2=...` | none | the static TGs of repeater `<id>`, in the options syntax of hotspots; every TG must be in the TG map |
| `BlockProtocols` | | protocols blocked to and from the repeaters, as for the other protocols |
| `Debug` | false | logs the packets the master drops (XCMP/XNL, data, unknown opcodes) |

A reload (SIGHUP) reads the TG map, the static TGs of the registered repeaters,
`TalkerAlias`, `DynamicTimeout`, `FallbackDmrId`, `Debug` and the master's
settings (key, allow lists, timeout) again. Repeaters that are no longer
allowed are removed; a new `MasterId` removes all of them, and they register
again with the new one.

A repeater's urfd callsign comes from the DMR ID database. A repeater ID that is
not in it gets a callsign of its own: `RPT<id>` up to 4 digits, `R<id>` up to 6
digits, and for longer IDs a unique form like `S02N9C7` (a letter and five
base-36 digits for the ID without its last digit, then that digit).

## Admin

- **Admin page**: the section "IPSC repeaters" lists the registered repeaters
  with ID, callsign, address, mode, version, the modules of TS1 and TS2, and the
  times of the registration and of the last keep-alive. Its remove button drops
  a repeater; the repeater registers again on its own.
- **Admin socket**: `ipsc_list` (the repeaters), `ipsc_drop` with `id`; `status`
  holds `ipsc_active` and `ipsc_repeaters`, `tg_list` with `"protocol": "ipsc"`
  the TG map.

## Not supported

- Private calls from radio to radio (unit calls). A private call works only as
  on urfd's hotspots: to 4001–4026 (links the slot to module A–Z) and to 4000
  (unlinks).
- Data: SMS, GPS data and other IPSC data packets are dropped. A radio's
  position in the embedded LC of its voice (GPS Info LC) does reach urfd: last
  heard and, with urfd's `[APRS]` upload, aprs.fi.
- XCMP/XNL, traffic between the repeaters (they see only the master), IPv6.

## Origins

The protocol code is ported from these projects, all GPLv3 or later.

| Project | Repository | Commit |
|---|---|---|
| RYSEN | ShaYmez/RYSEN | 4af599c |
| DMRlink | n0mjs710/DMRlink | 1f50db2 |
| ipsc2hbp | n0mjs710/ipsc2hbp | b85edda |
| dmr_utils3 | n0mjs710/dmr_utils3 | 079d3e4 |
| urfd-ng (`DMRMMDVMProtocol.cpp`, `DMRMMDVMClient.cpp`) | jcmerg/urfd-ng | c199d53 |

## Deviations from the originals

DMR coding (`core/Bptc.cpp`, from dmr_utils3 `bptc.py` and `rs129.py`):

- Embedded LC: dmr_utils3's `encode_emblc` takes bit 24 of the LC twice where the second one is bit 25. The port takes bit 25, so that an embedded LC decodes back to itself.
- `BptcDecodeLc` checks the RS(12,9) parity of the LC (with either mask) and fails on a mismatch; `decode_full_lc` has no check.
- The self test of `rs129.py` names the parity `da4d5a` for its LC; the right one is `dad45a` (as the comment in `bptc.py` and real traffic have it), which the tests use.

IPSC authentication (`ipsc/IpscAuth.cpp`, from RYSEN `ipsc_master.py`):

- The digest is compared in constant time; Python's `==` is not.

IPSC voice translator (`ipsc/IpscVoice.cpp`, from RYSEN `ipsc_voice.py`):

- Talker alias: RYSEN's own alias embedding (`talker_alias.py`) is left out. Outbound, the embedded LC that urfd's DMRD carries (its talker alias, a GPS LC) goes to the repeater unchanged. The voice LC is sent instead when the DMRD has none or the repeater turned the alias off.
- Embedded LC from the repeater: the repeater's embedded LC fragments (bursts B to E) go into the DMRD unchanged, so a radio's GPS Info LC or talker alias reaches urfd. RYSEN rebuilds them from the voice LC; here that only happens when the repeater's fragment is null.
- Embedded LC source per superframe: the first fragment of a superframe decides whether all four come from the repeater (or the DMRD) or all four from the voice LC, so a superframe never mixes two LCs.
- Inbound call boundary (as ipsc2hbp `translator.py`): XPR8400 firmware changes the IPSC call seq every superframe when it interleaves a talker alias. So a voice burst ends the stream only on an RTP timestamp jump of more than 8000 (or another peer), not on another call seq. A TERM needs only an active stream of the same peer.
- A HEAD with the same call seq but an RTP jump starts a new stream too. This is also a deviation from ipsc2hbp, which compares only the call seq at a HEAD.
- Call identity (as ipsc2hbp): DMRD source and destination come from the call's LC, not from the packet header, which carries alias bytes on a talker alias superframe.
- Late entry (as ipsc2hbp): the stream starts at a burst E with the embedded LC flag (0x10) set, the LC error flag (0x80) clear and the FLCO of a group (0x00) or private (0x03) voice LC. RYSEN requires the control byte to be exactly 0x16.
- Superframe re-sync (as ipsc2hbp): burst A (control flag 0x40) resets the superframe position after a lost burst.
- Private calls (as ipsc2hbp): the voice LC built for a private call has FLCO 0x03, matching the DMRD unit flag.
- Timers: Twisted `callLater` becomes `Poll(now)` / `NextDeadline()`. Every outbound packet goes through the send callback, including the HEAD that RYSEN's `handle_outbound` returns.
- Outbound cadence: a slot sent late by less than a slot keeps the cadence, the next one is due 60 ms after this one was due. RYSEN counts 60 ms from every late callback, so the wake-up lateness adds up: the wire ran at some 62 ms a burst, slower than a real-time source, and a 40 s call lost 15 bursts to the delivery backlog bound. After a stall of a slot or more it still counts from now and never sends overdue slots back to back. The price: a slot late by L (under 60 ms) is followed by the next one after 60 ms − L, so from 30 ms of lateness on that burst moves up by more than half a slot (down to 1 ms at 59 ms), which RYSEN avoids on purpose; the wake-up lateness is normally 1–2 ms, and a repeater takes one early burst as jitter.
- Outbound gaps: the first empty 60 ms slot waits up to one slot for its burst before it goes out as silence, so a source a little slower than real time or a burst late on the network slips the cadence instead. When the source falls further behind (its delay jumps by more than the buffered slots plus that wait: a hotspot on a mobile network, a tcd hiccup), silence slots go out, and the first burst after them re-anchors the call: it goes out at once in the next wire position, the cadence counts from it, and the later bursts follow it with an offset between their DMRD superframe position and the wire's, so the wire still runs A..F (a superframe with an offset takes the voice LC as embedded LC). The call stays one call (one HEAD, one call seq), and no burst is lost; the silence slots stay in it and the delay stays raised. The call ends only on urfd's TERM, or after 1.6 s without any burst (urfd's stream timeout) with a synthesized TERM. RYSEN sends silence at once, keeps a late burst at the head of the queue, where it blocks every later one, and ends the call after `MAX_SYNTH_BURSTS` (6) silence slots: a source with a delay jump of more than about 120 ms, or a slightly slow one, had its call cut in two and lost audio.
- A voice header or terminator DMRD whose LC fails its RS(12,9) check is sent with the LC built from source and destination.
- RYSEN tests not ported, because they cover RYSEN's own announcements and alias: `encode_reflector_private_speech`, `reflector_session_drops_stale_talker_alias`, `encode_skips_alias_when_repeater_opts_out`, `begin_reflector_encode_session_keeps_call_seq`.

IPSC master (`ipsc/IpscMaster.cpp`, from RYSEN `ipsc_master.py` and the session mapping of `ipsc_proxy.py`):

- Star topology: the repeaters do not see each other. `MASTER_REG_REPLY` reports one peer (the master) and every `PEER_LIST_REPLY` holds only the requesting repeater's own entry, where RYSEN counts and lists all registered peers.
- One socket, sessions keyed by peer ID, each with its own voice translator: voice from urfd for a repeater goes to that repeater only (`ipsc_proxy.py` ran one master process per repeater; RYSEN sends to all peers). A packet counts for a session only when it comes from the session's IP.
- NAT rebind: a re-registration with the same ID from the same IP and a new port updates the port and keeps the session. A re-registration from another IP is refused, as in RYSEN.
- The downlink port follows the source port of every authenticated packet from the session's IP, as in `ipsc_proxy.py`, so a NAT rebind needs no new registration. A repeater whose public IP changes is refused until its old session has timed out.
- Keep-alive, `MASTER_ALIVE_REQ`, `PEER_LIST_REQ` and `DE_REG_REQ` are honoured only from the session's IP (RYSEN checks the ID alone for alive and de-registration).
- No proxy messages (`PRIN`/`PRCL`), no selfcare, no ACL files and no `send_config`; `AllowedIds` and `AllowedIps` of the configuration stand in for the ACLs. XCMP/XNL, group and private data and unknown opcodes are dropped.
- `Reconfigure` changes the allow lists, the timeout, the talker alias switch and the key at once; sessions that are no longer allowed are removed. A changed master ID removes every session (reason `reconfigured`), so no repeater sees two master IDs; the repeaters register again. A changed time slot rule applies to new sessions only.
- `Drop` ends one session on the admin's request; RYSEN has no such command.
- `MaxRepeaters` defaults to 64; RYSEN's `MAX_PEERS` defaults to 1 (one master per repeater behind `ipsc_proxy.py`), while this star topology serves many repeaters on one master.
- Not ported from ipsc2hbp: RSSI, the silence substitution for bad voice and `check_call_timeouts`. urfd's stream timeout covers hanging inbound streams.

Repeater core (`core/RepeaterDmr.cpp`, `core/RepeaterClient.cpp`, from urfd-ng `DMRMMDVMProtocol.cpp` and `DMRMMDVMClient.cpp`):

- Login, authentication, users, `RPTC`/`RPTO`, keep-alives and the credential store are left out; the vendor protocol does them and hands over the repeaters (`AddRepeater`, `RemoveRepeater`) and the DMRD frames (`DmrdIn`).
- A frame is dropped unless the repeater with its repeater ID is a client at exactly the sender's address; MMDVM checks the client in each branch alone.
- `AddRepeater` takes the place of the login: the gatekeeper's `MayLink`; a known repeater at a new address has its streams and pending calls closed and its client replaced, its slots kept (as MMDVM does on a NAT rebind); the static TGs are applied every time. `RemoveRepeater` closes the repeater's streams and pending calls first.
- The callsign of a repeater that is not in the DMR ID database is a valid, unique one of its own (see above).
- RPT1 of a call's header is that callsign too. MMDVM takes RPT1 from the DMR ID database alone; for a repeater ID that is not in it the header is invalid and the call opens only with its first voice, and a call without voice (a link to a TG, TG 4000) does nothing.
- `TalkerAlias = false` sends no talker alias at all, neither urfd's own nor the source's.
- `FallbackDmrId`, `TalkerAlias` and `DynamicTimeout` are the plugin's own keys and are read again on a reload; MMDVM reads `FallbackDmrId` once.
- The dynamic module's timeout is the plugin's own (`DynamicTimeout` of `[IPSC]`), which each repeater's client hands to urfd (`DynamicTimeout()`), so urfd's expiry check and dashboard use it; MMDVM's is a class static shared with urfd's hotspots.
- The plugin declares DMR as its codec (`GetCodec()`), so urfd routes it like its DMR protocols: it only gets DMR streams, or transcoded ones on transcoded modules.
- The queue's frames go out as DMRD records through the vendor protocol, after the clients lock, instead of datagrams to the hotspots.
- The part of MMDVM's task after the receive (stream and pending call timeouts, link TGs, TG TTLs, dynamic modules) is `TaskDmr()`, which the vendor protocol's task calls.

## Trademarks

Motorola, MOTOTRBO and IP Site Connect are trademarks of Motorola Trademark
Holdings, LLC. Hytera is a trademark of Hytera Communications Corporation
Limited. The names only say which equipment the plugin works with. This project
is not affiliated with, endorsed or supported by either company.

## License

GPLv3 or later, see LICENSE.
