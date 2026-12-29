# urfd repeater plugin

**English** | [Deutsch](README.de.md)

Two urfd plugins that connect DMR repeaters directly to the reflector:

- `ipsc.so`: Motorola IPSC repeaters (IP Site Connect, e.g. MOTOTRBO
  XPR/SLR/DR repeaters), settings in `[IPSC]` of `urfd.ini`;
- `hytera.so`: Hytera IP Multi-Site Connect repeaters (e.g. RD985, RD625,
  HR1065), settings in `[Hytera]`. Hytera: built after RYSEN, not tested on a
  real repeater.

urfd is the master; each repeater registers with it. A repeater's time slots
work like the slots of an MMDVM hotspot on urfd's `[MMDVM]`: a talkgroup is a
module, a slot carries the modules of its static TGs and the one it keyed up on
last. Either plugin runs alone, or both side by side; each is built in a
namespace of its own.

**Requirement**: urfd-ng 4.50.5 or later. The plugin fits only the urfd it was
built against (version, build options and class layouts are checked at load
time), so rebuild it with every urfd update.

## Build and install

Clone this repository into `plugins/repeater/` of the urfd-ng checkout:

```sh
git clone <this repository> plugins/repeater
```

- **Docker**: the image builds every `plugins/<name>/` with urfd and puts
  `ipsc.so` and `hytera.so` into `/usr/local/lib/urfd/`.
- **Natively**: `make plugins` in `reflector/` builds both, `sudo make
  plugins-install` copies them. By hand from here: `make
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
  `ipsc.so` and `hytera.so`, as it refuses the urfd symbols that stay open; that
  is expected. The objects go to `build/ipsc/` and `build/hytera/`.

Then load one or both in `urfd.ini`:

```ini
[Plugins]
Load = /usr/local/lib/urfd/ipsc.so
Load = /usr/local/lib/urfd/hytera.so
```

## IPSC repeater setup (CPS)

urfd takes the place of the IPSC master. In an existing IPSC network the master
repeater becomes a peer too, and every site points at urfd. In the CPS of each
repeater (network settings, IP Site Connect):

- **Link type**: Peer
- **Master IP**: the public IPv4 address of urfd
- **Master UDP port**: `Port` of `[IPSC]` (56002); open it in the firewall for UDP
- **Peer UDP port**: the repeater's own port, e.g. 56002 as well
- **Authentication**: on, with the key of `AuthKey` (up to 40 hex digits)
- **Repeater ID**: its own DMR ID; `AllowedIds` can list the IDs urfd takes

## IPSC configuration (urfd.ini)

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
ColourCode = 1                     # before a repeater has transmitted
ColourCode123456 = 3               # repeater 123456 always on colour code 3
Callsign123456 = N0CAL             # its callsign in urfd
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
| `Callsign<id> = <callsign>` | none | the callsign of repeater `<id>` (1–4294967295) in urfd, before its own one and the DMR ID database: 3 to 7 letters and digits, with a digit, not three digits first, at most three letters after the last digit. Anything else is an error, so is one ID twice |
| `BlockProtocols` | | protocols blocked to and from the repeaters, as for the other protocols |
| `Debug` | false | logs the packets the master drops (XCMP/XNL, data that is not carried, unknown opcodes) |
| `ColourCode` | 1 | the colour code of what goes to a repeater until the master has learned one from it and none is configured for it, 0–15; anything else is an error |
| `ColourCode<id> = <n>` | none | the colour code of repeater `<id>` (1–4294967295), 0–15, which wins over the learned one. A value outside 0–15 is an error, so is one ID twice (`ColourCode123456` and `ColourCode0123456` are the same ID) |

A reload (SIGHUP) reads the TG map, the static TGs and callsigns of the registered repeaters,
`TalkerAlias`, `DynamicTimeout`, `FallbackDmrId`, `Debug` and the master's
settings (key, allow lists, timeout, `ColourCode`, `ColourCode<id>`) again.
Repeaters that are no longer allowed are removed; a new `MasterId` removes all
of them, and they register again with the new one. A changed colour code takes
effect without a new registration.

Colour code: what goes to an IPSC repeater carries its colour code: the slot
type byte of voice header and terminator, and the EMB byte of voice bursts B to
F. IPSC carries both as the repeater decoded them, without their FEC; the AMBE
bits stay as they are. The master learns the colour code per repeater from what
it sends: the slot types of its headers and terminators (only when the data
type fits and the LC passes its RS(12,9) check) and the EMBs of its voice
bursts B to F (only with PI 0, the LCSS of the burst's position and not all
zero). A header or terminator sets the first value at once, an EMB only when
the next clean field agrees (IPSC carries the EMB without any FEC); a change
needs the new value in two consecutive fields, and is logged once. A call
already going out keeps the colour code it began with. Until the master has
learned one, `ColourCode` holds
(default 1); `ColourCode<id>` fixes it and wins over a learned one (a mismatch
is logged once). The learned value lives as long as the session: a
re-registration from the same IP keeps it, a new session (after a timeout or a
de-registration) starts from `ColourCode` again. The DMRD towards urfd stays on
colour code 1. Tested against the simulator on colour code 3, not on a real
repeater on another colour code than 1.

A repeater's urfd callsign is the first of these: `Callsign<id>` of its section,
a Hytera repeater's own callsign from RDAC when urfd takes it as a callsign (3
to 7 letters and digits, with a digit, not three digits first, at most three
letters after the last digit), the DMR ID database. The gatekeeper checks that
callsign, so a blacklist or whitelist entry for it applies. A repeater ID with none of them
gets a callsign of its own: `RPT<id>` up to 4 digits, `R<id>` up to 6
digits, and for longer IDs a unique form like `S02N9C7` (a letter and five
base-36 digits for the ID without its last digit, then that digit).

## Hytera repeater setup (CPS)

urfd takes the place of the Hytera IP Multi-Site master. In the CPS of each
repeater (from RYSEN's `doc/hytera.md`, "CPS programming"):

- **Repeater type**: Slave. **Network Authentication**: blank. **Voice and
  Data** and **RDAC**: on.
- **Master IP**: the public IPv4 address of urfd.
- **Ports**: P2P 50000, Voice and Data 50001, RDAC 50002, the same on every
  repeater (with another `Port`: `Port`, `Port+1`, `Port+2`). urfd answers the
  service negotiation with a redirect that moves each repeater onto a port pair
  of its own (`Port+1+2i` and `Port+2+2i`), so do not program a second repeater
  to 50003/50004.
- **Licence**: Hytera's IP Multi-Site Connect is a paid licence of the
  repeater. It must already be enabled in CPS; the plugin does not enable it,
  and the operator must hold the licence.
- Turning an existing Hytera master into a Slave is the operator's job.
- **No authentication**: Hytera IP Multi-Site has none here (Network
  Authentication blank). Any host that reaches `Port` can register as a
  repeater, take a port pair and send or receive voice. Restrict it with
  `AllowedIps`, `Identity` lines and `AllowedIds`, or with the firewall.

**Firewall and Docker**: open (or publish) UDP `Port` to `Port+2*MaxRepeaters`,
with the defaults 50000–50032. In a Docker Compose file:

```yaml
    ports:
      - "50000-50032:50000-50032/udp"
```

**HR1065 without RDAC**: its P2P registration carries no ID, so it needs an
`Identity` line with `HMTP`, e.g. `Identity123456 = 192.0.2.10,HMTP`. Its media
then comes as HMTP on the P2P port.

**Firmware**: A8 and A9 firmware use the same exchange (RYSEN tested both on one
master, `doc/hytera.md`), so there is no firmware switch.

**Limits**:

- Two repeaters behind one public IP cannot both register: a session is the
  repeater's IP address.
- Repeaters with RDAC off (`NORDAC`, `HMTP`) get no live RSSI, no model,
  firmware or frequencies, and no callsign of their own.
- Not tested on a real repeater: the protocol code follows RYSEN, whose
  Hytera support was field-tested on RD985, RD625 and HR1065.
- Colour code: what goes to a repeater carries its colour code (the slot type
  of header and terminator, the EMB of voice bursts B to F, the media field at
  offset 20; terminators keep zeros there). The master learns it per session
  from what the repeater sends: the slot types of its headers and terminators
  and the EMBs of its voice bursts, only from fields without a bit error and
  not all zero. The first such field sets it; a change needs the new value in
  two consecutive fields, and is logged once. A call already going out keeps
  the colour code it began with. Until a field without bit error has arrived,
  `ColourCode` holds (default 1); an `Identity` line with `CC<n>` fixes it and
  wins over a learned one (a mismatch is logged once). A new registration
  forgets the learned value (another repeater may register behind the same
  IP): outbound goes back to `ColourCode` until the repeater transmits again,
  so set `CC<n>` for a repeater off colour code 1. Tested against the
  simulator on colour code 3, not on a real repeater on another colour code
  than 1.

## Hytera configuration (urfd.ini)

```ini
[Hytera]
Enable = true
Port = 50000
MaxRepeaters = 16                  # service ports 50001-50032
AllowedIds = 123456,123457,123458  # empty: every repeater
Identity123457 = 192.0.2.10,HMTP   # an HR1065 without RDAC at this IP is 123457
Identity123458 = 192.0.2.11,CC3    # repeater 123458 at this IP, always colour code 3
Callsign123457 = N0CAL             # its callsign in urfd
ColourCode = 1                     # before a repeater has transmitted
TGs = auto
Repeater123456 = TS1=9001;TS2=9002
```

The keys are stored as `hytera<Key>` in urfd's configuration.

| Key | Default | Meaning |
|---|---|---|
| `Enable` | false | starts the protocol |
| `Port` | 50000 | UDP port of P2P, 1024–65534; `Port + 2*MaxRepeaters` must not pass 65535; a change needs a restart |
| `MaxRepeaters` | 16 | repeaters at once, 1–256; the service ports are `Port+1` … `Port+2*MaxRepeaters` (repeater pair i: DMR `Port+1+2i`, RDAC `Port+2+2i`); a change needs a restart |
| `Identity<id> = <ipv4>[,HMTP][,NORDAC][,CC<n>]` | none | a repeater registering from that IP is `<id>` (1–16777215). `HMTP` is for an HR1065 without RDAC (HMTP media on the P2P port, announced at once), `NORDAC` skips the RDAC exchange, `CC<n>` (0–15, e.g. `CC3`) is its colour code, which wins over the learned one. Flags are case-insensitive. An ID or an IP twice is an error (`Identity123456` and `Identity0123456` are the same ID), so is a colour code outside 0–15 or `CC` twice |
| `ColourCode` | 1 | the colour code of what goes to a repeater until a field without bit error has arrived from it and none is configured for it, 0–15; anything else is an error |
| `AllowedIds`, `AllowedIps`, `KeepaliveTimeout`, `TalkerAlias`, `DynamicTimeout`, `FallbackDmrId`, `TG<n>`, `TGs`, `Repeater<id>`, `Callsign<id>`, `BlockProtocols`, `Debug` | as `[IPSC]` | as in `[IPSC]`; `Debug` logs what the master drops and the RDAC identities |

A `Repeater<id>` line twice for one ID is an error, in both sections. A reload
(SIGHUP) works as for `[IPSC]`: the TG map, the static TGs and callsigns of the registered
repeaters, `TalkerAlias`, `DynamicTimeout`, `FallbackDmrId`, `Debug`, and the
allow lists, the timeout, the identities and `ColourCode`. A repeater whose `Identity` line
appears, goes or changes is removed and registers again; a change of its `CC<n>` alone
takes effect without that.

## Private calls and messages

`[Private] Enable = true` of urfd (docs/CONFIGURATION.md there) turns private
calls and text messages on for the repeaters too; the plugins have no key of their own for it. A
radio at a repeater then calls a radio at a hotspot or at another repeater of
either make, or a station of another mode that urfd carries private calls to
(M17), and is called by them.

- A radio is reached at the repeater and on the slot where it was heard last. A
  repeater's own ID is no station: nobody answers there.
- The two slots of a repeater carry calls independently, also from one slot to
  the other. A slot with a call on it is busy.
- The commands stay commands: 4000 (unlinks), 4001–4026 (link the slot to module
  A–Z) and the TGs of the TG map.
- `TalkerAlias = false` holds for private calls too: every superframe then
  carries the voice LC.
- An encrypted private call is refused.
- With `[Private]` off, a private call only does what the commands do, and data
  is dropped.

Private text messages (SMS) take the same ways, at an IPSC repeater as private
data packets, at a Hytera repeater as its SMS. `[Private] Messages` of urfd
switches them off alone.

- Between DMR stations a message goes along as it is, whatever its format, and
  so do the acknowledgements. A repeater gets every preamble that came in and
  sends no more of them than that: a radio with battery saver on may miss a
  message from a source that sends few.
- urfd's log names both stations of a message, its length and what became of it,
  never what is in it.
- Rate 1 data is not carried to a repeater: such a message is dropped, with its
  line in the log. Nor are an IPSC repeater's raw blocks (packet type 0x1F), in
  which it hands on what it did not decode.
- An IPSC repeater takes no data within about 2 s after voice and 1 s after
  other data on a slot: a message waits for that long, and its log line with it.
  Voice does not wait; it drops what is left of a message on its slot, and the
  log says so. So it does when the repeater leaves, or when more than 256 bursts
  wait for one slot of a repeater.
- An IPSC repeater replaces the header of a defined short data message by a copy
  of a preamble. Nobody can read such a message from a radio there; one in
  Motorola's text format or in the UDP format of the DMR standard is not affected.

A text to a talkgroup goes from a repeater to every other repeater and hotspot on
the module of that talkgroup, and from them to the repeater, each time on the
slot and the talkgroup it has the module on; at an IPSC repeater as group data
packets, at a Hytera repeater as its SMS to a group.

- urfd reads the text (Motorola's format, that of the DMR standard and Hytera's)
  and sends it on in the sender's format, unconfirmed and with one preamble. An
  encrypted or damaged one goes nowhere, nor does any other data to a talkgroup.
- The repeater must be on the module, by a static TG or its dynamic one: a text
  links none. The repeater it came from does not get it back.
- A text waits up to a minute for a free slot, and the log names the talkgroup
  and the repeater that it did not reach.
- What counts for the calls of a station counts for its texts: gatekeeper,
  `[Access]`, `BlockProtocols`. `[Private] Messages` switches them off too.

The numbers of urfd's services (`[Service.<id>]`) and of `[APRS]` (`Numbers`) are
reached from a repeater as well:

- A radio writes to a service and calls it, and gets its texts and calls. The
  service sees the station with `"auth":"none"`: a repeater does not check who
  its radios are.
- A radio's registration (ARS) and position (LRRP) as data to a number of
  `[APRS]` go to aprs.fi, urfd acknowledges them and asks for the next ones, and
  the text commands (`APRS`, `APRS OFF` …) work.
- At a Hytera repeater only what it hands on as private data over its DMR port
  counts. Its own registration and GPS services (RRS, GPS) are not offered: what
  a repeater keeps for them does not reach urfd.

urfd's `[Access]` counts for a repeater as for a hotspot: a module its callsign
or ID may not listen on is on neither slot, also when it is one of its static
TGs, and what its radios may talk on goes by their own IDs.

## Admin

- **Admin page**: the section "IPSC repeaters" lists the registered repeaters
  with ID, callsign, address, mode, version, the modules of TS1 and TS2, the
  colour code, and the times of the registration and of the last keep-alive. Its remove button drops
  a repeater; the repeater registers again on its own.
- **Admin socket**: `ipsc_list` (the repeaters), `ipsc_drop` with `id`; `status`
  holds `ipsc_active`, `ipsc_version` and `ipsc_repeaters`, `tg_list` with
  `"protocol": "ipsc"` the TG map. A row has `colour_code` (what goes to the
  repeater, 0–15; the page's column CC) and `colour_code_source` (`learned`,
  `configured` or `default`) besides the fields of the page.
- **Hytera**: the section "Hytera repeaters" lists ID, callsign, address,
  mode (`P2P` or `HMTP`), model, firmware, TX and RX frequency, the live RSSI of
  both slots, the modules of TS1 and TS2, the colour code and the times; its remove button drops
  a repeater. On the admin socket: `hytera_list`, `hytera_drop` with `id`;
  `status` holds `hytera_active`, `hytera_version` and `hytera_repeaters`,
  `tg_list` with `"protocol": "hytera"` the TG map. A row has `id`, `callsign`,
  `ip`, `p2p_port`, `dmr_port`, `rdac_port` (the master's port pair of the
  repeater, `Port+1+2i` and `Port+2+2i`), `since`, `last_keepalive`, `mode`, `model` (the hardware string up to
  its first `-`), `hardware`, `firmware`, `serial`, `rdac_callsign`, `tx_mhz`,
  `rx_mhz` (3 decimals, empty when unknown), `rssi_ts1`, `rssi_ts2` (`"-71
  dBm"`, empty when none), `ts1`, `ts2`, `colour_code` (what goes to the
  repeater, 0–15; the page's column CC) and `colour_code_source` (`learned`,
  `configured` or `default`).

## Not supported

- Data to a group other than texts, and positions as data to an ID that is no number of urfd's
  `[APRS]`: urfd does not read them. A radio's position in the embedded LC of its
  voice (GPS Info LC) reaches urfd in any case: last heard and, with urfd's
  `[APRS]` upload, aprs.fi.
- XCMP/XNL, traffic between the repeaters (they see only the master), IPv6.

## Origins

The protocol code is ported from these projects, GPLv3 or later unless noted.

| Project | Repository | Commit |
|---|---|---|
| RYSEN (IPSC and Hytera) | ShaYmez/RYSEN | 4af599c |
| DMRlink | n0mjs710/DMRlink | 1f50db2 |
| ipsc2hbp | n0mjs710/ipsc2hbp | b85edda |
| dmr_utils3 | n0mjs710/dmr_utils3 | 079d3e4 |
| dmrgo (IPSC call info and data packets), MIT, © 2023-2026 Jacob McSwain | USA-RedDragon/dmrgo | v2.0.8 |
| ipsc2mmdvm (IPSC data, captures), MIT, © 2025-2026 Jacob McSwain | USA-RedDragon/ipsc2mmdvm | ccc0c69 |
| urfd-ng (`DMRMMDVMProtocol.cpp`, `DMRMMDVMClient.cpp`) | jcmerg/urfd-ng | c199d53 |
| urfd-ng (rate 3/4 trellis, `DmrData.cpp`) | jcmerg/urfd-ng | 0830d17 |

## Deviations from the originals

DMR coding (`core/Bptc.cpp`, from dmr_utils3 `bptc.py` and `rs129.py`):

- Embedded LC: dmr_utils3's `encode_emblc` takes bit 24 of the LC twice where the second one is bit 25. The port takes bit 25, so that an embedded LC decodes back to itself.
- `BptcDecodeLc` checks the RS(12,9) parity of the LC (with either mask) and fails on a mismatch; `decode_full_lc` has no check.
- The self test of `rs129.py` names the parity `da4d5a` for its LC; the right one is `dad45a` (as the comment in `bptc.py` and real traffic have it), which the tests use.
- `BptcBuildBurst` encodes the slot type (Golay(20,8), `core/ColourCode.cpp`) for a colour code given, 1 by default; RYSEN's `ipsc_voice.py` has the two slot types of colour code 1 as constants.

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
- Encrypted private calls: the privacy bit of the call info byte (0x80, from dmrgo) becomes the privacy bit of the header's LC and the PI bit of the EMB in the DMRD, by which urfd refuses the call.
- Timers: Twisted `callLater` becomes `Poll(now)` / `NextDeadline()`. Every outbound packet goes through the send callback, including the HEAD that RYSEN's `handle_outbound` returns.
- Outbound cadence: a slot sent late by less than a slot keeps the cadence, the next one is due 60 ms after this one was due. RYSEN counts 60 ms from every late callback, so the wake-up lateness adds up: the wire ran at some 62 ms a burst, slower than a real-time source, and a 40 s call lost 15 bursts to the delivery backlog bound. After a stall of a slot or more it still counts from now and never sends overdue slots back to back. The price: a slot late by L (under 60 ms) is followed by the next one after 60 ms − L, so from 30 ms of lateness on that burst moves up by more than half a slot (down to 1 ms at 59 ms), which RYSEN avoids on purpose; the wake-up lateness is normally 1–2 ms, and a repeater takes one early burst as jitter.
- Outbound gaps: the first empty 60 ms slot waits up to one slot for its burst before it goes out as silence, so a source a little slower than real time or a burst late on the network slips the cadence instead. When the source falls further behind (its delay jumps by more than the buffered slots plus that wait: a hotspot on a mobile network, a tcd hiccup), silence slots go out, and the first burst after them re-anchors the call: it goes out at once in the next wire position, the cadence counts from it, and the later bursts follow it with an offset between their DMRD superframe position and the wire's, so the wire still runs A..F (a superframe with an offset takes the voice LC as embedded LC). The call stays one call (one HEAD, one call seq), and no burst is lost; the silence slots stay in it and the delay stays raised. The call ends only on urfd's TERM, or after 1.6 s without any burst (urfd's stream timeout) with a synthesized TERM. RYSEN sends silence at once, keeps a late burst at the head of the queue, where it blocks every later one, and ends the call after `MAX_SYNTH_BURSTS` (6) silence slots: a source with a delay jump of more than about 120 ms, or a slightly slow one, had its call cut in two and lost audio.
- A voice header or terminator DMRD whose LC fails its RS(12,9) check is sent with the LC built from source and destination.
- Colour code: RYSEN and ipsc2hbp send colour code 1 (the slot type byte `0x11`/`0x12` after the RS parity of header and terminator, the EMB byte of bursts B to F from the colour code 1 table) and read none. Here the slot type byte and the EMB byte go out on the session's colour code, pinned for each outbound stream, and the translator reports the colour code of a clean inbound field: a header or terminator whose data type fits and whose LC passes its RS(12,9) check, or the EMB byte of a burst B to F at a known superframe position with PI 0, the LCSS of that position and not all zero. The AMBE bits and the DMRD towards urfd stay as before.
- RYSEN tests not ported, because they cover RYSEN's own announcements and alias: `encode_reflector_private_speech`, `reflector_session_drops_stale_talker_alias`, `encode_skips_alias_when_repeater_opts_out`, `begin_reflector_encode_session_keeps_call_seq`.

IPSC master (`ipsc/IpscMaster.cpp`, from RYSEN `ipsc_master.py` and the session mapping of `ipsc_proxy.py`):

- Star topology: the repeaters do not see each other. `MASTER_REG_REPLY` reports one peer (the master) and every `PEER_LIST_REPLY` holds only the requesting repeater's own entry, where RYSEN counts and lists all registered peers.
- One socket, sessions keyed by peer ID, each with its own voice translator: voice from urfd for a repeater goes to that repeater only (`ipsc_proxy.py` ran one master process per repeater; RYSEN sends to all peers). A packet counts for a session only when it comes from the session's IP.
- NAT rebind: a re-registration with the same ID from the same IP and a new port updates the port and keeps the session. A re-registration from another IP is refused, as in RYSEN.
- The downlink port follows the source port of every authenticated packet from the session's IP, as in `ipsc_proxy.py`, so a NAT rebind needs no new registration. A repeater whose public IP changes is refused until its old session has timed out.
- Keep-alive, `MASTER_ALIVE_REQ`, `PEER_LIST_REQ` and `DE_REG_REQ` are honoured only from the session's IP (RYSEN checks the ID alone for alive and de-registration).
- No proxy messages (`PRIN`/`PRCL`), no selfcare, no ACL files and no `send_config`; `AllowedIds` and `AllowedIps` of the configuration stand in for the ACLs. XCMP/XNL and unknown opcodes are dropped.
- Data (`ipsc/IpscData.cpp`; RYSEN drops it) follows dmrgo and ipsc2mmdvm: the packets of opcode 0x84 (private) and 0x83 (to a group) with the burst types 3, 6, 7 and 8, the end flag on the last block that the header announces, the 0x13 packet when a call breaks off, and the waits after voice and data. The RSSI field goes out as 0. The master's flags have the data bit while urfd's `[Private]` is on.
- `Reconfigure` changes the allow lists, the timeout, the talker alias switch and the key at once; sessions that are no longer allowed are removed. A changed master ID removes every session (reason `reconfigured`), so no repeater sees two master IDs; the repeaters register again. A changed time slot rule applies to new sessions only.
- `Drop` ends one session on the admin's request; RYSEN has no such command.
- Colour code: each session learns the repeater's colour code from its clean fields (a header or terminator sets the first value at once, an EMB only when the next clean field agrees; a change on two consecutive fields, logged once) and sends on it; `[IPSC] ColourCode` holds before that and `ColourCode<id>` wins over a learned one. RYSEN sends colour code 1 to every repeater.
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
- The dynamic module's timeout is the plugin's own (`DynamicTimeout` of `[IPSC]` or `[Hytera]`), which each repeater's client hands to urfd (`DynamicTimeout()`), so urfd's expiry check and dashboard use it; MMDVM's is a class static shared with urfd's hotspots.
- The plugin declares DMR as its codec (`GetCodec()`), so urfd routes it like its DMR protocols: it only gets DMR streams, or transcoded ones on transcoded modules.
- The queue's frames go out as DMRD records through the vendor protocol, after the clients lock, instead of datagrams to the hotspots.
- The encoding of DMRD frames and the private calls are urfd's own (`CDmrPrivateProtocol`, `reflector/DmrPrivate.h`). A repeater is found by its ID besides its address, and what goes to a repeater waits until the vendor protocol is out of its own calls.
- The part of MMDVM's task after the receive (stream and pending call timeouts, link TGs, TG TTLs, dynamic modules) is `TaskDmr()`, which the vendor protocol's task calls.
- The parsing of the lists and options of a section (`AllowedIds`, `AllowedIps`, `Repeater<id>`) is in `core/RepeaterConfig`, without urfd, for both plugins.
- The keys `[IPSC]` and `[Hytera]` share are read by `CRepeaterIni` (`core/RepeaterIni`), one place for both sections.
- A configured callsign (`Callsign<id>`) and a repeater's own (Hytera RDAC), both checked by `RepeaterCallsignFromVendor`, come before the DMR ID database; MMDVM has only the database.
- `AddRepeater` takes the first of the two and refreshes it on every call; a changed callsign replaces the client (streams closed, slots and Info kept). The vendor layer always passes the last known one, as an empty one clears it.
- `RepeaterCallsign` is a member, with those callsigns of the repeaters in a map under a mutex, as the task thread and the admin socket both read it.

Hytera (`hytera/`, from RYSEN `hytera_const.py`, `hytera_master.py`, `hytera_proxy.py`, `hytera_rdac_meta.py` and `hytera_voice.py`):

- One master serves many repeaters on one P2P port, sessions keyed by the repeater's IP, each with its own pair of DMR and RDAC ports from a pool of `MaxRepeaters` (RYSEN: one proxy process with internal slots). There is no `PRIN`/`PRCL` proxy control and no proxy process.
- HMTP on the shared P2P port: RYSEN runs an HR1065 without RDAC on a direct stanza with the fixed triple 50000/50001/50002. Here it uses the shared P2P port for its HMTP media, its ID comes from the `Identity` line, and it still gets a pair from the pool if it asks for DMR/RDAC service.
- `Identity<id>` lines stand in for `HYTERA_REPEATER_ID`, `HMTP_MODE` and `RDAC_DISCOVERY` of RYSEN's direct stanzas.
- Every datagram from a session's IP keeps the session alive (RYSEN `_touch_hytera_peer` touches it on some packets only).
- The DMR and RDAC ports of a pair answer only the IP of the session that owns the pair (RYSEN answers anyone's 00 with 41).
- A refused repeater is logged once per source IP, a full pool once until a pair is free again (a refused repeater retries every few seconds).
- How long after a service negotiation the second registration still counts as the expected follow-up is `IDENTITY_WAIT_S` (10 s, RYSEN: a literal 10).
- A re-registration gets a fresh RDAC state, so the transaction counter restarts at its first poll number and no repeater ID of the old session is left (RYSEN resets the step and the metadata only).
- An RDAC exchange that has brought no ID within the wait starts again with the next 00 (RYSEN restarts it only at a new registration).
- An RSSI reading that is NaN counts as no sample (RYSEN raises an error).
- At RDAC step 3 nothing is sent until the master has checked the ID (RYSEN sends `RDAC_STEP3_REQUEST` before it clears a refused peer).
- Media before the repeater ID is known is dropped before the translation, so no stream opens without the ID, and logged once per session (RYSEN translates first and warns once per master).
- No ACL checks on media: urfd's gatekeeper and `BlockProtocols` decide. A private call goes to the core as with IPSC.
- Data, private and to a group, has a translator of its own (`hytera/HyteraData.cpp`), so that a data burst leaves the stream, the call and the wire sequence of the slot's voice alone. A header behind blocks and a pause of 1.6 s begin a new stream, not only a preamble. The first burst of a message to the repeater goes at once whatever its type, the slot is held until 1.6 s after the last one, and a call that begins before that goes out behind the message; RYSEN holds it for good and drops the header of such a call. Outbound, urfd gives a message one stream ID: RYSEN's joining of streams is left out. Unknown media goes to `Debug` only, no JSONL capture file; wake-up and Hytera sync bursts, duplicates and a terminator without its stream are silent.
- Inbound call boundary: a step of the wire sequence of more than `INBOUND_SEQ_GAP` (50) packets either way ends the call on that slot (RYSEN compares only for equality). A header after voice of the same call, or after such a gap, opens a new stream.
- Late entry: a voice burst without the open stream of its call opens a new stream (RYSEN drops it). Outbound there is no late join (urfd has no such signal): a stream without its header takes the headerless path.
- Outbound gap: RYSEN never ends an outbound call that lost its terminator. After 1.6 s without a DMRD on the slot (urfd's stream timeout) a synthesized terminator unkeys the repeater at once, and the slot of the pacer starts afresh.
- Colour code: RYSEN reads none and sends colour code 1 (urfd's bursts as they are, `11 11` in the media field at offset 20). Here the master learns the repeater's colour code from the slot types of its headers and terminators and the EMBs of its voice bursts B to F (fields without a bit error and not all zero only; a change needs two consecutive fields) and writes it into everything it sends: the slot type of header and terminator (Golay(20,8) encoded again), the EMB of bursts B to F (QR(16,7), PI and LCSS kept; an EMB beyond correction gets PI 0 and the LCSS of its position), the field at offset 20 (the colour code in each nibble, as the captures show: `11 11` on the RD985's colour code 1, `55 55` on the HR1065's 5). The AMBE bits stay; a call keeps the colour code it began with. Until a field without bit error has arrived, `ColourCode` holds; `CC<n>` of an `Identity` line wins over a learned one. Terminators keep RYSEN's zero field at offset 20.
- Outbound embedded LC: a superframe whose burst B carries no embedded LC (urfd leaves every other superframe so, for MMDVMHost to fill in) gets the voice LC in bursts B to E, with the EMB of the repeater's colour code, so that a radio joining late learns the call. A superframe with an embedded LC from urfd (its talker alias, a GPS LC) goes out unchanged. RYSEN passes the burst unchanged; its Homebrew sources carry MMDVMHost's LC.
- Pacer: the `jitter_depth` argument of `enqueue` was dropped (RYSEN uses it only for late join). A full queue drops voice bursts alone, never data, a voice header or a terminator. Data has a limit of its own: more than 256 bursts on a slot are refused. There is no reactor: `Enqueue` and `Poll` take the clock.
- `Drop` (the admin's remove button) and `Reconfigure` (a reload: allow lists, timeout, identities) have no counterpart in RYSEN, which reads its configuration once.
- The repeater's RDAC callsign, unless `Callsign<id>` names another, is its urfd callsign before the DMR ID database, and the gatekeeper checks it.
- RYSEN tests not ported: the SMS tests on joined streams and on RYSEN's trace (`obp_sms_*`, `hotspot_sms_*`, `trace_skips_voice_hex_and_logs_sms`; the others are in `tests/t_hytera_data.cpp` and `tests/t_hytera_master.cpp`), the late-join tests (`midstream_join_*`, `midstream_join_replaces_stale_queue_and_buffers_three_bursts`), the proxy-control and selfcare tests, the isolate and explicit-triple tests of `test_hytera_proxy.py`, and the group-only gate of `encode_group`. `voice_without_header_is_dropped` became `voice_without_header_opens_late_entry_stream`.

## Trademarks

Motorola, MOTOTRBO and IP Site Connect are trademarks of Motorola Trademark
Holdings, LLC. Hytera, IP Multi-Site Connect and the repeater models RD985,
RD625 and HR1065 are trademarks of Hytera Communications Corporation Limited.
The names only say which equipment the plugins work with. This project is not
affiliated with, endorsed or supported by either company.

## License

GPLv3 or later, see LICENSE.
