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
- Timers: Twisted `callLater` becomes `Poll(now)` / `NextDeadline()`. Every outbound packet goes through the send callback, including the HEAD that RYSEN's `handle_outbound` returns.
- A voice header or terminator DMRD whose LC fails its RS(12,9) check is sent with the LC built from source and destination.
- RYSEN tests not ported, because they cover RYSEN's own announcements and alias: `encode_reflector_private_speech`, `reflector_session_drops_stale_talker_alias`, `encode_skips_alias_when_repeater_opts_out`, `begin_reflector_encode_session_keeps_call_seq`.

## License

GPLv3 or later, see LICENSE.
