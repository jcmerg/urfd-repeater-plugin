# urfd-Repeater-Plugin

[English](README.md) | **Deutsch**

Ein urfd-Plugin, das Motorola-IPSC-Repeater (IP Site Connect, z. B.
MOTOTRBO-Repeater der Reihen XPR/SLR/DR) direkt an den Reflektor anbindet,
später auch Hytera-IP-Multi-Site-Repeater. urfd ist der IPSC-Master; jeder
Repeater meldet sich dort als Peer an. Die Zeitschlitze eines Repeaters
arbeiten wie die Slots eines MMDVM-Hotspots an urfds `[MMDVM]`: eine
Sprechgruppe ist ein Modul, ein Slot trägt die Module seiner statischen TGs
und das, auf dem er zuletzt gesendet hat.

Das Plugin wird als `ipsc.so` geladen, seine Einstellungen stehen im Abschnitt
`[IPSC]` der `urfd.ini`.

**Voraussetzung**: urfd-ng 4.48.2 oder neuer. Das Plugin passt nur zu dem urfd,
gegen das es gebaut wurde (Version, Build-Optionen und Klassen-Layouts werden
beim Laden geprüft); also nach jedem urfd-Update neu bauen.

## Bauen und installieren

Dieses Repository nach `plugins/repeater/` des urfd-ng-Checkouts klonen:

```sh
git clone <dieses Repository> plugins/repeater
```

- **Docker**: das Image baut jedes `plugins/<name>/` mit urfd und legt
  `ipsc.so` nach `/usr/local/lib/urfd/`.
- **Nativ**: `make plugins` in `reflector/` baut es, `sudo make
  plugins-install` kopiert es. Von Hand von hier aus: `make
  URFD=/pfad/zu/urfd-ng/reflector` und `sudo make install` (`URFD=` ist
  vorgegeben mit `../../reflector`; dort muss `urfd.mk` liegen, das
  `reflector/build.sh` aus `config/urfd.mk` kopiert).
- **Tests**: `make check` führt die Host-Tests des Protokollcodes aus. Es
  braucht kein urfd, nur OpenSSLs libcrypto (`CHECK_CFLAGS=` / `CHECK_LIBS=`,
  wo pkg-config es nicht findet).
- Ziel ist Linux mit GCC, wie bei urfd. Unter macOS lehnt clang die Flags
  `-MMD -MD` unter `-Werror` ab und findet `nlohmann/json.hpp` nicht von selbst;
  die Objekte übersetzen mit `CXX="c++ -Wno-unused-command-line-argument
  -I<Verzeichnis mit nlohmann/json.hpp>"`. Der macOS-Linker bindet `ipsc.so`
  nicht, weil er die offenen urfd-Symbole ablehnt; das ist so erwartet.

Dann in der `urfd.ini` laden:

```ini
[Plugins]
Load = /usr/local/lib/urfd/ipsc.so
```

## Repeater einrichten (CPS)

urfd nimmt den Platz des IPSC-Masters ein. In einem bestehenden IPSC-Netz wird
auch der bisherige Master-Repeater zum Peer, und jeder Standort zeigt auf urfd.
In der CPS jedes Repeaters (Netzwerkeinstellungen, IP Site Connect):

- **Link-Typ**: Peer
- **Master-IP**: die öffentliche IPv4-Adresse von urfd
- **Master-UDP-Port**: `Port` aus `[IPSC]` (56002); in der Firewall für UDP öffnen
- **Peer-UDP-Port**: der eigene Port des Repeaters, z. B. ebenfalls 56002
- **Authentifizierung**: an, mit dem Schlüssel aus `AuthKey` (bis zu 40 Hex-Ziffern)
- **Repeater-ID**: seine eigene DMR-ID; `AllowedIds` kann die IDs aufzählen, die urfd annimmt

## Konfiguration (urfd.ini)

```ini
[IPSC]
Enable = true
Port = 56002
MasterId = 123000                  # die DMR-ID des Masters (urfd), nicht die eines Repeaters
AuthKey = 0123456789abcdef         # der IPSC-Authentifizierungsschlüssel der Repeater
AllowedIds = 123456                # leer: jeder Repeater
TGs = auto                         # jedes Modul mit [Modules] TG<M>, auf TS2
TG9001 = A,TS1
Repeater123456 = TS1=9001;TS2=9002 # die statischen TGs von Repeater 123456
```

Die Schlüssel liegen als `ipsc<Key>` in urfds Konfiguration.

| Schlüssel | Vorgabe | Bedeutung |
|---|---|---|
| `Enable` | false | startet das Protokoll |
| `Port` | 56002 | UDP-Port des Masters, 1024–65535; eine Änderung braucht einen Neustart |
| `MasterId` | keine | die DMR-ID des Masters, 1–4294967295; Pflicht, wenn eingeschaltet |
| `AuthKey` | keiner | der IPSC-Authentifizierungsschlüssel, hex, bis zu 40 Ziffern (links mit Nullen aufgefüllt). Leer: keine Authentifizierung |
| `RequireAuth` | true | ohne `AuthKey` startet urfd nicht, so wie `[MMDVM]` nicht ungesichert startet; `RequireAuth = false` lässt Repeater ohne Authentifizierung zu: jeder Host kann sich als Repeater anmelden (bis `MaxRepeaters`, echte Repeater werden verdrängt) und Verkehr einspeisen oder empfangen; ohne Schlüssel `AllowedIps`/`AllowedIds` nutzen. IPSC hat keine Nonce, mitgeschnittene signierte Pakete lassen sich auch mit Schlüssel wiederholen |
| `AllowedIds` | leer = alle | Komma-Liste der Repeater-IDs, die sich anmelden dürfen |
| `AllowedIps` | leer = alle | Komma-Liste der IPv4-Adressen, von denen sich Repeater anmelden dürfen |
| `KeepaliveTimeout` | 60 | Sekunden ohne Paket, bis ein Repeater entfernt wird, 10–600 |
| `MaxRepeaters` | 64 | gleichzeitig angemeldete Repeater, 1–1024 |
| `TsPreferCallInfo` | false | der Zeitschlitz eines Sprach-Bursts aus dem Call-Info-Byte statt aus dem Burst-Typ (für Links, die beides vertauschen) |
| `TalkerAlias` | true | der Talker Alias im Embedded LC zu den Repeatern |
| `DynamicTimeout` | 5 | Minuten, die ein Slot das Modul behält, auf dem er zuletzt gesendet hat, 0 = ohne Ablauf, wie `[MMDVM]` (0–1440) |
| `FallbackDmrId` | 0 | die DMR-ID für Anrufer aus anderen Betriebsarten ohne eigene, wie `[MMDVM]`; 0 verwirft sie |
| `TG<n> = <M>[,TS1\|TS2]` | | die TG-Zuordnung, wie `[MMDVM]`: TG `<n>` ist Modul `<M>` auf diesem Slot (TS2, wenn keiner angegeben ist) |
| `TGs = auto[,TS1\|TS2]` | | jedes Modul mit Sprechgruppe (`[Modules] TG<M>`) bekommt sie als TG, auf TS2, wenn kein Slot genannt ist; eine `TG`-Zeile des Moduls oder der Nummer hat Vorrang |
| `Repeater<id> = TS1=<tg>[,<tg>];TS2=...` | keine | die statischen TGs von Repeater `<id>`, in der Options-Syntax der Hotspots; jede TG muss in der TG-Zuordnung stehen |
| `BlockProtocols` | | Protokolle, die zu und von den Repeatern gesperrt sind, wie bei den anderen Protokollen |
| `Debug` | false | protokolliert die Pakete, die der Master verwirft (XCMP/XNL, Daten, unbekannte Opcodes) |

Ein Reload (SIGHUP) liest die TG-Zuordnung, die statischen TGs der angemeldeten
Repeater, `TalkerAlias`, `DynamicTimeout`, `FallbackDmrId`, `Debug` und die
Einstellungen des Masters (Schlüssel, Zulassungslisten, Timeout) neu ein.
Repeater, die nicht mehr zugelassen sind, werden entfernt; eine neue `MasterId`
entfernt alle, und sie melden sich mit der neuen wieder an.

Das urfd-Rufzeichen eines Repeaters kommt aus der DMR-ID-Datenbank. Eine
Repeater-ID, die dort fehlt, bekommt ein eigenes: `RPT<id>` bis 4 Ziffern,
`R<id>` bis 6 Ziffern, und für längere IDs eine eindeutige Form wie `S02N9C7`
(ein Buchstabe und fünf Base-36-Ziffern für die ID ohne ihre letzte Ziffer,
dann diese Ziffer).

## Admin

- **Admin-Seite**: der Abschnitt "IPSC repeaters" listet die angemeldeten
  Repeater mit ID, Rufzeichen, Adresse, Modus, Version, den Modulen von TS1 und
  TS2 und den Zeiten der Anmeldung und des letzten Keep-alive. Sein
  Entfernen-Knopf wirft einen Repeater hinaus; der Repeater meldet sich von
  selbst wieder an.
- **Admin-Socket**: `ipsc_list` (die Repeater), `ipsc_drop` mit `id`; `status`
  enthält `ipsc_active` und `ipsc_repeaters`, `tg_list` mit
  `"protocol": "ipsc"` die TG-Zuordnung.

## Nicht unterstützt

- Einzelrufe von Funkgerät zu Funkgerät (Unit Calls). Ein Einzelruf wirkt nur
  wie an urfds Hotspots: an 4001–4026 (verbindet den Slot mit Modul A–Z) und an
  4000 (trennt).
- Daten: SMS, GPS-Daten und andere IPSC-Datenpakete werden verworfen. Die
  Position eines Funkgeräts im Embedded LC seiner Sprache (GPS Info LC) kommt
  dagegen bei urfd an: in Last Heard und, mit urfds `[APRS]`-Upload, bei aprs.fi.
- XCMP/XNL, Verkehr zwischen den Repeatern (sie sehen nur den Master), IPv6.

## Herkunft

Der Protokollcode ist aus diesen Projekten portiert, alle GPLv3 oder neuer.

| Projekt | Repository | Commit |
|---|---|---|
| RYSEN | ShaYmez/RYSEN | 4af599c |
| DMRlink | n0mjs710/DMRlink | 1f50db2 |
| ipsc2hbp | n0mjs710/ipsc2hbp | b85edda |
| dmr_utils3 | n0mjs710/dmr_utils3 | 079d3e4 |
| urfd-ng (`DMRMMDVMProtocol.cpp`, `DMRMMDVMClient.cpp`) | jcmerg/urfd-ng | c199d53 |

## Abweichungen von den Originalen

DMR-Codierung (`core/Bptc.cpp`, aus dmr_utils3 `bptc.py` und `rs129.py`):

- Embedded LC: `encode_emblc` aus dmr_utils3 nimmt Bit 24 des LC zweimal, wo das zweite Bit 25 ist. Die Portierung nimmt Bit 25, damit ein Embedded LC wieder zu sich selbst decodiert.
- `BptcDecodeLc` prüft die RS(12,9)-Parität des LC (mit beiden Masken) und schlägt bei Abweichung fehl; `decode_full_lc` prüft nichts.
- Der Selbsttest von `rs129.py` nennt für sein LC die Parität `da4d5a`; richtig ist `dad45a` (so der Kommentar in `bptc.py` und echter Verkehr), und damit rechnen die Tests.

IPSC-Authentifizierung (`ipsc/IpscAuth.cpp`, aus RYSEN `ipsc_master.py`):

- Der Digest wird in konstanter Zeit verglichen; Pythons `==` tut das nicht.

IPSC-Sprachübersetzer (`ipsc/IpscVoice.cpp`, aus RYSEN `ipsc_voice.py`):

- Talker Alias: RYSENs eigene Alias-Einbettung (`talker_alias.py`) entfällt. Ausgehend geht das Embedded LC, das urfds DMRD trägt (sein Talker Alias, ein GPS-LC), unverändert zum Repeater. Stattdessen geht das Voice LC, wenn das DMRD keins hat oder der Repeater den Alias abgeschaltet hat.
- Embedded LC vom Repeater: die Embedded-LC-Fragmente des Repeaters (Bursts B bis E) gehen unverändert ins DMRD, damit das GPS Info LC oder der Talker Alias eines Funkgeräts urfd erreicht. RYSEN baut sie aus dem Voice LC neu; hier geschieht das nur, wenn das Fragment des Repeaters leer ist.
- Quelle des Embedded LC je Superframe: das erste Fragment eines Superframes entscheidet, ob alle vier vom Repeater (bzw. aus dem DMRD) oder alle vier aus dem Voice LC kommen; ein Superframe mischt nie zwei LCs.
- Gesprächsgrenze eingehend (wie ipsc2hbp `translator.py`): XPR8400-Firmware ändert die IPSC-Call-Seq in jedem Superframe, wenn sie einen Talker Alias einflicht. Ein Sprach-Burst beendet den Stream deshalb nur bei einem RTP-Zeitstempelsprung von mehr als 8000 (oder einem anderen Peer), nicht bei einer anderen Call-Seq. Ein TERM braucht nur einen aktiven Stream desselben Peers.
- Ein HEAD mit gleicher Call-Seq, aber RTP-Sprung beginnt ebenfalls einen neuen Stream. Das weicht auch von ipsc2hbp ab, das beim HEAD nur die Call-Seq vergleicht.
- Identität des Gesprächs (wie ipsc2hbp): Quelle und Ziel des DMRD kommen aus dem LC des Gesprächs, nicht aus dem Paketkopf, der in einem Talker-Alias-Superframe Alias-Bytes trägt.
- Late Entry (wie ipsc2hbp): der Stream beginnt an einem Burst E mit gesetztem Embedded-LC-Flag (0x10), gelöschtem LC-Fehler-Flag (0x80) und dem FLCO eines Gruppen- (0x00) oder Einzel-Voice-LC (0x03). RYSEN verlangt genau das Steuerbyte 0x16.
- Superframe-Neusynchronisation (wie ipsc2hbp): Burst A (Steuer-Flag 0x40) setzt die Position im Superframe nach einem verlorenen Burst zurück.
- Einzelrufe (wie ipsc2hbp): das Voice LC eines Einzelrufs hat FLCO 0x03, passend zum Unit-Flag des DMRD.
- Timer: Twisteds `callLater` wird zu `Poll(now)` / `NextDeadline()`. Jedes ausgehende Paket geht über den Sende-Callback, auch der HEAD, den RYSENs `handle_outbound` zurückgibt.
- Sendetakt: Ein Slot, der weniger als einen Slot zu spät hinausgeht, hält den Takt; der nächste ist 60 ms nach dem Soll-Zeitpunkt dieses Slots fällig. RYSEN zählt die 60 ms ab jedem verspäteten Callback, so summiert sich die Weckverspätung: Auf der Leitung kam rund alle 62 ms ein Burst, langsamer als eine Echtzeitquelle, und ein 40-s-Ruf verlor 15 Bursts an die Obergrenze des Ausgabepuffers. Nach einem Hänger von einem Slot oder mehr zählt er weiter ab jetzt und sendet nie überfällige Slots direkt hintereinander. Der Preis: Auf einen Slot, der L (unter 60 ms) zu spät hinausgeht, folgt der nächste nach 60 ms − L; ab 30 ms Verspätung rückt dieser Burst also um mehr als einen halben Slot vor (bis auf 1 ms bei 59 ms), was RYSEN mit Absicht vermeidet. Die Weckverspätung liegt normal bei 1–2 ms, und ein Repeater nimmt einen einzelnen frühen Burst als Jitter.
- Ausgabe-Lücken: Der erste leere 60-ms-Slot wartet bis zu einen Slot auf seinen Burst, bevor er als Stille hinausgeht; eine etwas langsamere Quelle oder ein im Netz verspäteter Burst verschiebt so den Takt. Fällt die Quelle weiter zurück (ihre Verzögerung springt um mehr als die gepufferten Slots plus diese Wartezeit: ein Hotspot im Mobilfunk, ein Hänger von tcd), gehen Stille-Slots hinaus, und der erste Burst danach verankert den Ruf neu: Er geht sofort in der nächsten Position auf der Leitung hinaus, der Takt zählt ab ihm, und die späteren Bursts folgen ihm mit einem Versatz zwischen ihrer DMRD-Superframe-Position und der auf der Leitung, sodass die Leitung weiter A..F durchläuft (ein Superframe mit Versatz trägt das Voice-LC als Embedded LC). Der Ruf bleibt ein Ruf (ein HEAD, eine Call-Seq), kein Burst geht verloren; die Stille-Slots bleiben darin, und die Verzögerung bleibt erhöht. Der Ruf endet nur mit urfds TERM oder nach 1,6 s ohne jeden Burst (urfds Stream-Timeout) mit einem synthetisierten TERM. RYSEN sendet sofort Stille, lässt einen verspäteten Burst vorn in der Warteschlange stehen, wo er alle späteren aufhält, und beendet den Ruf nach `MAX_SYNTH_BURSTS` (6) Stille-Slots: Bei einem Verzögerungssprung von mehr als etwa 120 ms oder einer etwas langsamen Quelle riss der Ruf ab und verlor Audio.
- Ein Voice-Header- oder Terminator-DMRD, dessen LC die RS(12,9)-Prüfung nicht besteht, geht mit dem LC aus Quelle und Ziel hinaus.
- Nicht portierte RYSEN-Tests, weil sie RYSENs eigene Ansagen und Aliase betreffen: `encode_reflector_private_speech`, `reflector_session_drops_stale_talker_alias`, `encode_skips_alias_when_repeater_opts_out`, `begin_reflector_encode_session_keeps_call_seq`.

IPSC-Master (`ipsc/IpscMaster.cpp`, aus RYSEN `ipsc_master.py` und der Sitzungszuordnung von `ipsc_proxy.py`):

- Sterntopologie: die Repeater sehen einander nicht. `MASTER_REG_REPLY` meldet einen Peer (den Master), und jedes `PEER_LIST_REPLY` enthält nur den eigenen Eintrag des anfragenden Repeaters, wo RYSEN alle angemeldeten Peers zählt und aufführt.
- Ein Socket, Sitzungen nach Peer-ID, jede mit eigenem Sprachübersetzer: Sprache von urfd für einen Repeater geht nur an diesen Repeater (`ipsc_proxy.py` hatte einen Master-Prozess je Repeater; RYSEN sendet an alle Peers). Ein Paket zählt für eine Sitzung nur, wenn es von deren IP kommt.
- NAT-Rebind: eine erneute Anmeldung mit gleicher ID von gleicher IP und neuem Port übernimmt den Port und behält die Sitzung. Eine erneute Anmeldung von anderer IP wird abgelehnt, wie bei RYSEN.
- Der Port Richtung Repeater folgt dem Quellport jedes authentifizierten Pakets von der IP der Sitzung, wie in `ipsc_proxy.py`; ein NAT-Rebind braucht so keine neue Anmeldung. Ein Repeater, dessen öffentliche IP wechselt, wird abgelehnt, bis seine alte Sitzung abgelaufen ist.
- Keep-alive, `MASTER_ALIVE_REQ`, `PEER_LIST_REQ` und `DE_REG_REQ` gelten nur von der IP der Sitzung (RYSEN prüft bei Alive und Abmeldung nur die ID).
- Keine Proxy-Nachrichten (`PRIN`/`PRCL`), kein Selfcare, keine ACL-Dateien und kein `send_config`; `AllowedIds` und `AllowedIps` der Konfiguration ersetzen die ACLs. XCMP/XNL, Gruppen- und Einzeldaten und unbekannte Opcodes werden verworfen.
- `Reconfigure` ändert Zulassungslisten, Timeout, Talker-Alias-Schalter und Schlüssel auf einmal; nicht mehr zugelassene Sitzungen werden entfernt. Eine geänderte Master-ID entfernt jede Sitzung (Grund `reconfigured`), damit kein Repeater zwei Master-IDs sieht; die Repeater melden sich neu an. Eine geänderte Zeitschlitz-Regel gilt nur für neue Sitzungen.
- `Drop` beendet eine Sitzung auf Wunsch des Admins; RYSEN hat keinen solchen Befehl.
- `MaxRepeaters` ist standardmäßig 64; RYSENs `MAX_PEERS` steht auf 1 (ein Master je Repeater hinter `ipsc_proxy.py`), während diese Sterntopologie viele Repeater an einem Master bedient.
- Nicht von ipsc2hbp übernommen: RSSI, der Stille-Ersatz bei schlechter Sprache und `check_call_timeouts`. Das Stream-Timeout von urfd deckt hängende eingehende Streams ab.

Repeater-Kern (`core/RepeaterDmr.cpp`, `core/RepeaterClient.cpp`, aus urfd-ng `DMRMMDVMProtocol.cpp` und `DMRMMDVMClient.cpp`):

- Login, Authentifizierung, Benutzer, `RPTC`/`RPTO`, Keep-alives und der Zugangsdatenspeicher entfallen; das Hersteller-Protokoll erledigt sie und übergibt die Repeater (`AddRepeater`, `RemoveRepeater`) und die DMRD-Frames (`DmrdIn`).
- Ein Frame wird verworfen, wenn der Repeater mit seiner Repeater-ID nicht genau an der Absenderadresse Client ist; MMDVM prüft den Client in jedem Zweig für sich.
- `AddRepeater` ersetzt den Login: `MayLink` des Gatekeepers; bei einem bekannten Repeater an neuer Adresse werden seine Streams und wartenden Rufe geschlossen und sein Client ersetzt, die Slots bleiben (wie MMDVM bei einem NAT-Rebind); die statischen TGs werden jedes Mal angewandt. `RemoveRepeater` schließt zuerst die Streams und wartenden Rufe des Repeaters.
- Das Rufzeichen eines Repeaters, der nicht in der DMR-ID-Datenbank steht, ist ein gültiges, eindeutiges eigenes (siehe oben).
- RPT1 im Header eines Rufs ist ebenfalls dieses Rufzeichen. MMDVM nimmt RPT1 allein aus der DMR-ID-Datenbank; bei einer Repeater-ID, die dort fehlt, ist der Header ungültig, der Ruf öffnet erst mit der ersten Sprache, und ein Ruf ohne Sprache (Link auf eine TG, TG 4000) bewirkt nichts.
- `TalkerAlias = false` sendet gar keinen Talker Alias, weder urfds eigenen noch den der Quelle.
- `FallbackDmrId`, `TalkerAlias` und `DynamicTimeout` sind eigene Schlüssel des Plugins und werden bei einem Reload neu gelesen; MMDVM liest `FallbackDmrId` einmal.
- Der Ablauf des dynamischen Moduls ist der eigene des Plugins (`DynamicTimeout` aus `[IPSC]`); der von MMDVM ist eine Klassenvariable, die urfds Hotspots teilen. Der Client jedes Repeaters gibt ihn urfd über `DynamicTimeout()` weiter, sodass urfds Ablaufprüfung und Dashboard ihn verwenden.
- Das Plugin meldet DMR als Codec (`GetCodec()`); urfd leitet es wie seine DMR-Protokolle: es bekommt nur DMR-Streams, auf transcodierten Modulen die transcodierten.
- Die Frames der Warteschlange gehen als DMRD-Sätze über das Hersteller-Protokoll hinaus, nach der Client-Sperre, statt als Datagramme an die Hotspots.
- Der Teil von MMDVMs Task nach dem Empfang (Timeouts von Streams und wartenden Rufen, Link-TGs, TG-Lebensdauer, dynamische Module) ist `TaskDmr()`, das der Task des Hersteller-Protokolls aufruft.

## Marken

Motorola, MOTOTRBO und IP Site Connect sind Marken der Motorola Trademark
Holdings, LLC. Hytera ist eine Marke der Hytera Communications Corporation
Limited. Die Namen sagen nur, mit welchen Geräten das Plugin arbeitet. Dieses
Projekt ist mit keinem der beiden Unternehmen verbunden und wird von ihnen
weder empfohlen noch unterstützt.

## Lizenz

GPLv3 oder neuer, siehe LICENSE.
