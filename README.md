# urfd repeater plugin

An urfd plugin that connects Motorola IPSC repeaters, and later Hytera IP Multi-Site repeaters, to the reflector.

## Build

    make URFD=/path/to/urfd-ng/reflector

The plugin is bound to the urfd version it is built against. `make check` runs the host tests and needs only OpenSSL's libcrypto.

## Origins

The protocol code is ported from these projects, all GPLv3 or later.

| Project | Repository | Commit |
|---|---|---|
| RYSEN | ShaYmez/RYSEN | 4af599c |
| DMRlink | n0mjs710/DMRlink | 1f50db2 |
| ipsc2hbp | n0mjs710/ipsc2hbp | b85edda |
| dmr_utils3 | n0mjs710/dmr_utils3 | 079d3e4 |

## Deviations from the originals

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
- A voice header or terminator DMRD whose LC fails its RS(12,9) check is sent with the LC built from source and destination.
- RYSEN tests not ported, because they cover RYSEN's own announcements and alias: `encode_reflector_private_speech`, `reflector_session_drops_stale_talker_alias`, `encode_skips_alias_when_repeater_opts_out`, `begin_reflector_encode_session_keeps_call_seq`.

IPSC master (`ipsc/IpscMaster.cpp`, from RYSEN `ipsc_master.py` and the session mapping of `ipsc_proxy.py`):

- Star topology: the repeaters do not see each other. `MASTER_REG_REPLY` reports one peer (the master) and every `PEER_LIST_REPLY` holds only the requesting repeater's own entry, where RYSEN counts and lists all registered peers.
- One socket, sessions keyed by peer ID, each with its own voice translator: voice from urfd for a repeater goes to that repeater only (`ipsc_proxy.py` ran one master process per repeater; RYSEN sends to all peers). A packet counts for a session only when it comes from the session's IP.
- NAT rebind: a re-registration with the same ID from the same IP and a new port updates the port and keeps the session. A re-registration from another IP is refused, as in RYSEN.
- The downlink port follows the source port of every authenticated packet from the session's IP, as in `ipsc_proxy.py`, so a NAT rebind needs no new registration. A repeater whose public IP changes is refused until its old session has timed out.
- Keep-alive, `MASTER_ALIVE_REQ`, `PEER_LIST_REQ` and `DE_REG_REQ` are honoured only from the session's IP (RYSEN checks the ID alone for alive and de-registration).
- No proxy messages (`PRIN`/`PRCL`), no selfcare, no ACL files and no `send_config`; `allowedIds` and `allowedIps` of the configuration stand in for the ACLs. XCMP/XNL, group and private data and unknown opcodes are dropped.
- `Reconfigure` changes the allow lists, the timeout, the talker alias switch and the key at once; sessions that are no longer allowed are removed. A changed master ID removes every session (reason `reconfigured`), so no repeater sees two master IDs; the repeaters register again. A changed timestamp rule applies to new sessions only.

## License

GPLv3 or later, see LICENSE.
