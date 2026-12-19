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

## License

GPLv3 or later, see LICENSE.
