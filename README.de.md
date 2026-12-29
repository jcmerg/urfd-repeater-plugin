# urfd-Repeater-Plugin

[English](README.md) | **Deutsch**

Zwei urfd-Plugins, die DMR-Repeater direkt an den Reflektor anbinden:

- `ipsc.so`: Motorola-IPSC-Repeater (IP Site Connect, z. B. MOTOTRBO-Repeater
  der Reihen XPR/SLR/DR), Einstellungen in `[IPSC]` der `urfd.ini`;
- `hytera.so`: Hytera-IP-Multi-Site-Connect-Repeater (z. B. RD985, RD625,
  HR1065), Einstellungen in `[Hytera]`. Hytera: nach RYSEN gebaut, nicht an
  einem echten Repeater getestet.

urfd ist der Master; jeder Repeater meldet sich dort an. Die Zeitschlitze eines
Repeaters arbeiten wie die Slots eines MMDVM-Hotspots an urfds `[MMDVM]`: eine
Sprechgruppe ist ein Modul, ein Slot trägt die Module seiner statischen TGs
und das, auf dem er zuletzt gesendet hat. Jedes Plugin läuft allein oder beide
nebeneinander; jedes wird in einem eigenen Namensraum gebaut.

**Voraussetzung**: urfd-ng 4.50.5 oder neuer. Das Plugin passt nur zu dem urfd,
gegen das es gebaut wurde (Version, Build-Optionen und Klassen-Layouts werden
beim Laden geprüft); also nach jedem urfd-Update neu bauen.

## Bauen und installieren

Dieses Repository nach `plugins/repeater/` des urfd-ng-Checkouts klonen:

```sh
git clone <dieses Repository> plugins/repeater
```

- **Docker**: das Image baut jedes `plugins/<name>/` mit urfd und legt
  `ipsc.so` und `hytera.so` nach `/usr/local/lib/urfd/`.
- **Nativ**: `make plugins` in `reflector/` baut beide, `sudo make
  plugins-install` kopiert sie. Von Hand von hier aus: `make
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
  und `hytera.so` nicht, weil er die offenen urfd-Symbole ablehnt; das ist so
  erwartet. Die Objekte landen in `build/ipsc/` und `build/hytera/`.

Dann eines oder beide in der `urfd.ini` laden:

```ini
[Plugins]
Load = /usr/local/lib/urfd/ipsc.so
Load = /usr/local/lib/urfd/hytera.so
```

## IPSC-Repeater einrichten (CPS)

urfd nimmt den Platz des IPSC-Masters ein. In einem bestehenden IPSC-Netz wird
auch der bisherige Master-Repeater zum Peer, und jeder Standort zeigt auf urfd.
In der CPS jedes Repeaters (Netzwerkeinstellungen, IP Site Connect):

- **Link-Typ**: Peer
- **Master-IP**: die öffentliche IPv4-Adresse von urfd
- **Master-UDP-Port**: `Port` aus `[IPSC]` (56002); in der Firewall für UDP öffnen
- **Peer-UDP-Port**: der eigene Port des Repeaters, z. B. ebenfalls 56002
- **Authentifizierung**: an, mit dem Schlüssel aus `AuthKey` (bis zu 40 Hex-Ziffern)
- **Repeater-ID**: seine eigene DMR-ID; `AllowedIds` kann die IDs aufzählen, die urfd annimmt

## IPSC-Konfiguration (urfd.ini)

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
ColourCode = 1                     # bevor ein Repeater gesendet hat
ColourCode123456 = 3               # Repeater 123456 immer auf Colour Code 3
Callsign123456 = N0CAL             # sein Rufzeichen in urfd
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
| `Callsign<id> = <Rufzeichen>` | keins | das Rufzeichen von Repeater `<id>` (1–4294967295) in urfd, vor seinem eigenen und der DMR-ID-Datenbank: 3 bis 7 Buchstaben und Ziffern, mit einer Ziffer, nicht drei Ziffern am Anfang, höchstens drei Buchstaben nach der letzten Ziffer. Alles andere ist ein Fehler, ebenso eine ID zweimal |
| `BlockProtocols` | | Protokolle, die zu und von den Repeatern gesperrt sind, wie bei den anderen Protokollen |
| `Debug` | false | protokolliert die Pakete, die der Master verwirft (XCMP/XNL, nicht übertragene Daten, unbekannte Opcodes) |
| `ColourCode` | 1 | der Colour Code dessen, was an einen Repeater geht, bis der Master einen von ihm gelernt hat und keiner für ihn eingestellt ist, 0–15; alles andere ist ein Fehler |
| `ColourCode<id> = <n>` | keiner | der Colour Code von Repeater `<id>` (1–4294967295), 0–15, der den gelernten schlägt. Ein Wert außerhalb 0–15 ist ein Fehler, ebenso eine ID zweimal (`ColourCode123456` und `ColourCode0123456` sind dieselbe ID) |

Ein Reload (SIGHUP) liest die TG-Zuordnung, die statischen TGs und Rufzeichen der angemeldeten
Repeater, `TalkerAlias`, `DynamicTimeout`, `FallbackDmrId`, `Debug` und die
Einstellungen des Masters (Schlüssel, Zulassungslisten, Timeout, `ColourCode`,
`ColourCode<id>`) neu ein. Repeater, die nicht mehr zugelassen sind, werden
entfernt; eine neue `MasterId` entfernt alle, und sie melden sich mit der neuen
wieder an. Ein geänderter Colour Code wirkt ohne neue Anmeldung.

Colour Code: Was an einen IPSC-Repeater geht, trägt seinen Colour Code: das
Slot-Type-Byte von Voice Header und Terminator und das EMB-Byte der
Sprach-Bursts B bis F. IPSC trägt beide so, wie der Repeater sie decodiert hat,
ohne ihre FEC; die AMBE-Bits bleiben, wie sie sind. Der Master lernt den Colour
Code je Repeater aus dem, was dieser sendet: den Slot Types seiner Header und
Terminatoren (nur wenn der Datentyp passt und das LC seine RS(12,9)-Prüfung
besteht) und den EMBs seiner Sprach-Bursts B bis F (nur mit PI 0, dem LCSS der
Position des Bursts und nicht ganz null). Ein Header oder Terminator setzt den
ersten Wert sofort, ein EMB nur, wenn das nächste saubere Feld übereinstimmt
(IPSC trägt den EMB ganz ohne FEC); ein Wechsel braucht den neuen Wert in zwei
aufeinanderfolgenden Feldern und wird einmal protokolliert. Ein Ruf, der schon
hinausgeht, behält den Colour Code, mit dem er begann. Bis der Master einen
gelernt hat, gilt `ColourCode`
(Vorgabe 1); `ColourCode<id>` legt ihn fest und schlägt den gelernten (eine
Abweichung wird einmal protokolliert). Der gelernte Wert lebt so lange wie die
Sitzung: eine erneute Anmeldung von derselben IP behält ihn, eine neue Sitzung
(nach einem Timeout oder einer Abmeldung) beginnt wieder mit `ColourCode`. Das
DMRD Richtung urfd bleibt auf Colour Code 1. Gegen den Simulator auf Colour
Code 3 getestet, nicht an einem echten Repeater mit anderem Colour Code als 1.

Das urfd-Rufzeichen eines Repeaters ist das erste von diesen: `Callsign<id>`
seines Abschnitts, das eigene Rufzeichen eines Hytera-Repeaters aus RDAC, wenn
urfd es als Rufzeichen annimmt (3 bis 7 Buchstaben und Ziffern, mit einer
Ziffer, nicht drei Ziffern am Anfang, höchstens drei Buchstaben nach der letzten
Ziffer), die DMR-ID-Datenbank. Der Gatekeeper prüft dieses Rufzeichen, ein
Eintrag in Black- oder Whitelist dafür gilt also. Eine Repeater-ID ohne eines davon
bekommt ein eigenes: `RPT<id>` bis 4 Ziffern,
`R<id>` bis 6 Ziffern, und für längere IDs eine eindeutige Form wie `S02N9C7`
(ein Buchstabe und fünf Base-36-Ziffern für die ID ohne ihre letzte Ziffer,
dann diese Ziffer).

## Hytera-Repeater einrichten (CPS)

urfd nimmt den Platz des Hytera-IP-Multi-Site-Masters ein. In der CPS jedes
Repeaters (nach RYSENs `doc/hytera.md`, "CPS programming"):

- **Repeater-Typ**: Slave. **Network Authentication**: leer. **Voice and
  Data** und **RDAC**: an.
- **Master-IP**: die öffentliche IPv4-Adresse von urfd.
- **Ports**: P2P 50000, Voice and Data 50001, RDAC 50002, auf jedem Repeater
  gleich (mit anderem `Port`: `Port`, `Port+1`, `Port+2`). urfd beantwortet die
  Dienst-Aushandlung mit einer Umleitung, die jeden Repeater auf ein eigenes
  Portpaar legt (`Port+1+2i` und `Port+2+2i`); einen zweiten Repeater also
  nicht auf 50003/50004 programmieren.
- **Lizenz**: Hyteras IP Multi-Site Connect ist eine kostenpflichtige Lizenz
  des Repeaters. Sie muss in der CPS bereits freigeschaltet sein; das Plugin
  schaltet sie nicht frei, und der Betreiber muss die Lizenz besitzen.
- Einen bestehenden Hytera-Master zum Slave umzustellen ist Sache des
  Betreibers.
- **Keine Authentifizierung**: Hytera IP Multi-Site hat hier keine (Network
  Authentication leer). Jeder Host, der `Port` erreicht, kann sich als
  Repeater anmelden, ein Portpaar belegen und Sprache senden oder empfangen.
  Mit `AllowedIps`, `Identity`-Zeilen und `AllowedIds` oder der Firewall
  einschränken.

**Firewall und Docker**: UDP `Port` bis `Port+2*MaxRepeaters` öffnen (bzw.
veröffentlichen), mit den Vorgaben 50000–50032. In einer Docker-Compose-Datei:

```yaml
    ports:
      - "50000-50032:50000-50032/udp"
```

**HR1065 ohne RDAC**: seine P2P-Anmeldung trägt keine ID; er braucht daher eine
`Identity`-Zeile mit `HMTP`, z. B. `Identity123456 = 192.0.2.10,HMTP`. Seine
Sprache kommt dann als HMTP auf dem P2P-Port.

**Firmware**: A8- und A9-Firmware nutzen denselben Ablauf (RYSEN hat beide an
einem Master getestet, `doc/hytera.md`); einen Firmware-Schalter gibt es nicht.

**Grenzen**:

- Zwei Repeater hinter einer öffentlichen IP können sich nicht beide anmelden:
  eine Sitzung ist die IP-Adresse des Repeaters.
- Repeater ohne RDAC (`NORDAC`, `HMTP`) bekommen keine Live-RSSI, kein Modell,
  keine Firmware oder Frequenzen und kein eigenes Rufzeichen.
- Nicht an einem echten Repeater getestet: der Protokollcode folgt RYSEN, dessen
  Hytera-Unterstützung an RD985, RD625 und HR1065 im Feld getestet wurde.
- Colour Code: Was an einen Repeater geht, trägt seinen Colour Code (den Slot
  Type von Header und Terminator, den EMB der Sprach-Bursts B bis F, das
  Mediafeld an Offset 20; Terminatoren behalten dort Nullen). Der Master lernt
  ihn je Sitzung aus dem, was der Repeater sendet: den Slot Types seiner
  Header und Terminatoren und den EMBs seiner Sprach-Bursts, nur aus Feldern
  ohne Bitfehler, die nicht ganz null sind. Das erste solche Feld setzt ihn;
  ein Wechsel braucht den neuen Wert in zwei aufeinanderfolgenden Feldern und
  wird einmal protokolliert. Ein Ruf, der schon hinausgeht, behält den Colour
  Code, mit dem er begann. Bis ein Feld ohne Bitfehler angekommen ist, gilt
  `ColourCode` (Vorgabe 1); eine `Identity`-Zeile mit `CC<n>` legt ihn fest
  und schlägt den gelernten (eine Abweichung wird einmal protokolliert). Eine
  neue Anmeldung vergisst den gelernten Wert (hinter derselben IP kann sich
  ein anderer Repeater anmelden): ausgehend gilt wieder `ColourCode`, bis der
  Repeater erneut sendet; für einen Repeater, der nicht auf Colour Code 1
  ist, daher `CC<n>` setzen. Gegen den Simulator auf Colour Code 3 getestet,
  nicht an einem echten Repeater mit anderem Colour Code als 1.

## Hytera-Konfiguration (urfd.ini)

```ini
[Hytera]
Enable = true
Port = 50000
MaxRepeaters = 16                  # Dienst-Ports 50001-50032
AllowedIds = 123456,123457,123458  # leer: jeder Repeater
Identity123457 = 192.0.2.10,HMTP   # ein HR1065 ohne RDAC unter dieser IP ist 123457
Identity123458 = 192.0.2.11,CC3    # Repeater 123458 unter dieser IP, immer Colour Code 3
Callsign123457 = N0CAL             # sein Rufzeichen in urfd
ColourCode = 1                     # bevor ein Repeater gesendet hat
TGs = auto
Repeater123456 = TS1=9001;TS2=9002
```

Die Schlüssel liegen als `hytera<Key>` in urfds Konfiguration.

| Schlüssel | Vorgabe | Bedeutung |
|---|---|---|
| `Enable` | false | startet das Protokoll |
| `Port` | 50000 | UDP-Port für P2P, 1024–65534; `Port + 2*MaxRepeaters` darf 65535 nicht übersteigen; eine Änderung braucht einen Neustart |
| `MaxRepeaters` | 16 | Repeater gleichzeitig, 1–256; die Dienst-Ports sind `Port+1` … `Port+2*MaxRepeaters` (Repeater-Paar i: DMR `Port+1+2i`, RDAC `Port+2+2i`); eine Änderung braucht einen Neustart |
| `Identity<id> = <ipv4>[,HMTP][,NORDAC][,CC<n>]` | keine | ein Repeater, der sich von dieser IP anmeldet, ist `<id>` (1–16777215). `HMTP` ist für einen HR1065 ohne RDAC (HMTP-Sprache auf dem P2P-Port, sofort angemeldet), `NORDAC` lässt den RDAC-Austausch aus, `CC<n>` (0–15, z. B. `CC3`) ist sein Colour Code, der den gelernten schlägt. Groß-/Kleinschreibung der Flags egal. Eine ID oder IP doppelt ist ein Fehler (`Identity123456` und `Identity0123456` sind dieselbe ID), ebenso ein Colour Code außerhalb 0–15 oder `CC` doppelt |
| `ColourCode` | 1 | der Colour Code dessen, was an einen Repeater geht, bis von ihm ein Feld ohne Bitfehler angekommen ist und solange keiner für ihn konfiguriert ist, 0–15; alles andere ist ein Fehler |
| `AllowedIds`, `AllowedIps`, `KeepaliveTimeout`, `TalkerAlias`, `DynamicTimeout`, `FallbackDmrId`, `TG<n>`, `TGs`, `Repeater<id>`, `Callsign<id>`, `BlockProtocols`, `Debug` | wie `[IPSC]` | wie in `[IPSC]`; `Debug` protokolliert, was der Master verwirft, und die RDAC-Identitäten |

Eine `Repeater<id>`-Zeile doppelt für eine ID ist in beiden Abschnitten ein
Fehler. Ein Reload (SIGHUP) wirkt wie bei `[IPSC]`: TG-Zuordnung, statische TGs
und Rufzeichen der angemeldeten Repeater, `TalkerAlias`, `DynamicTimeout`, `FallbackDmrId`,
`Debug` sowie Zulassungslisten, Timeout, Identitäten und `ColourCode`. Ein Repeater, dessen
`Identity`-Zeile hinzukommt, wegfällt oder sich ändert, wird entfernt und
meldet sich neu an; ändert sich nur sein `CC<n>`, wirkt das ohne Neuanmeldung.

## Einzelrufe und Nachrichten

`[Private] Enable = true` von urfd (docs/CONFIGURATION.de.md dort) schaltet
Einzelrufe und Textnachrichten auch für die Repeater ein; einen eigenen Schlüssel haben die Plugins
dafür nicht. Ein Funkgerät an einem Repeater ruft dann ein Funkgerät an einem
Hotspot oder an einem anderen Repeater beider Hersteller oder eine Station einer
anderen Betriebsart, zu der urfd Einzelrufe überträgt (M17), und wird von ihnen
gerufen.

- Ein Funkgerät ist an dem Repeater und auf dem Zeitschlitz erreichbar, wo es
  zuletzt gehört wurde. Die eigene ID eines Repeaters ist keine Station: dort
  antwortet niemand.
- Die beiden Zeitschlitze eines Repeaters übertragen Rufe unabhängig
  voneinander, auch von einem zum anderen. Ein Zeitschlitz mit einem Ruf ist
  besetzt.
- Die Befehle bleiben Befehle: 4000 (trennt), 4001–4026 (verbinden den
  Zeitschlitz mit Modul A–Z) und die TGs der TG-Zuordnung.
- `TalkerAlias = false` gilt auch für Einzelrufe: jeder Superframe trägt dann das
  Sprach-LC.
- Ein verschlüsselter Einzelruf wird abgelehnt.
- Ist `[Private]` aus, bewirkt ein Einzelruf nur, was die Befehle bewirken, und
  Daten werden verworfen.

Private Textnachrichten (SMS) nehmen dieselben Wege, an einem IPSC-Repeater als
private Datenpakete, an einem Hytera-Repeater als dessen SMS. `[Private]
Messages` von urfd schaltet nur sie ab.

- Zwischen DMR-Stationen geht eine Nachricht weiter, wie sie ist, unabhängig vom
  Format, ebenso die Bestätigungen. Ein Repeater bekommt jede Präambel, die
  hereinkam, und sendet nicht mehr als diese: ein Funkgerät mit Batteriesparmodus
  kann eine Nachricht verpassen, deren Quelle nur wenige sendet.
- Das Log von urfd nennt beide Stationen einer Nachricht, ihre Länge und was aus
  ihr wurde, nie ihren Inhalt.
- Daten mit Rate 1 werden nicht zu einem Repeater übertragen: so eine Nachricht
  wird verworfen, mit ihrer Zeile im Log. Auch die Rohblöcke eines IPSC-Repeaters
  (Pakettyp 0x1F), in denen er weitergibt, was er nicht dekodiert hat, werden
  nicht übertragen.
- Ein IPSC-Repeater nimmt etwa 2 s nach Sprache und 1 s nach anderen Daten auf
  einem Zeitschlitz keine Daten an: so lange wartet eine Nachricht und mit ihr
  ihre Zeile im Log. Sprache wartet nicht; sie verwirft, was auf ihrem Zeitschlitz
  von einer Nachricht übrig ist, und das Log nennt es. Ebenso, wenn der Repeater
  geht oder mehr als 256 Bursts auf einen Zeitschlitz eines Repeaters warten.
- Ein IPSC-Repeater ersetzt den Header einer Defined-Short-Data-Nachricht durch
  die Kopie einer Präambel. So eine Nachricht eines Funkgeräts dort kann niemand
  lesen; das Textformat von Motorola und das UDP-Format des DMR-Standards sind
  nicht betroffen.

Ein Text an eine Sprechgruppe geht von einem Repeater zu jedem anderen Repeater
und Hotspot auf dem Modul dieser Sprechgruppe und von diesen zum Repeater,
jeweils auf dem Zeitschlitz und der Sprechgruppe, auf denen er das Modul hat; an
einem IPSC-Repeater als Gruppen-Datenpakete, an einem Hytera-Repeater als dessen
SMS an eine Gruppe.

- urfd liest den Text (Motorolas Format, das des DMR-Standards und Hyteras) und
  sendet ihn im Format des Absenders weiter, unbestätigt und mit einer Präambel.
  Ein verschlüsselter oder beschädigter geht nirgendwohin, ebenso alle anderen
  Daten an eine Sprechgruppe.
- Der Repeater muss auf dem Modul sein, durch eine statische TG oder seine
  dynamische: ein Text verbindet keines. Der Repeater, von dem er kam, bekommt
  ihn nicht zurück.
- Ein Text wartet bis zu einer Minute auf einen freien Zeitschlitz, und das Log
  nennt die Sprechgruppe und den Repeater, den er nicht erreicht hat.
- Was für die Rufe einer Station gilt, gilt für ihre Texte: Gatekeeper,
  `[Access]`, `BlockProtocols`. `[Private] Messages` schaltet auch sie ab.

Auch die Nummern der Dienste von urfd (`[Service.<id>]`) und die von `[APRS]`
(`Numbers`) sind von einem Repeater aus erreichbar:

- Ein Funkgerät schreibt einem Dienst und ruft ihn, und es bekommt dessen Texte
  und Rufe. Der Dienst sieht die Station mit `"auth":"none"`: ein Repeater prüft
  nicht, wer seine Funkgeräte sind.
- Die Anmeldung (ARS) und die Position (LRRP) eines Funkgeräts als Daten an eine
  Nummer von `[APRS]` gehen zu aprs.fi, urfd bestätigt sie und fragt die nächsten
  ab, und die Textbefehle (`APRS`, `APRS OFF` …) wirken.
- An einem Hytera-Repeater zählt nur, was er als private Daten über seinen
  DMR-Port weitergibt. Seine eigenen Dienste für Anmeldung und GPS (RRS, GPS)
  werden nicht angeboten: was ein Repeater für sie zurückhält, erreicht urfd nicht.

`[Access]` von urfd gilt für einen Repeater wie für einen Hotspot: ein Modul, das
sein Rufzeichen oder seine ID nicht hören darf, liegt auf keinem Zeitschlitz, auch
wenn es zu seinen statischen TGs gehört, und worauf seine Funkgeräte sprechen
dürfen, richtet sich nach deren eigenen IDs.

## Admin

- **Admin-Seite**: der Abschnitt "IPSC repeaters" listet die angemeldeten
  Repeater mit ID, Rufzeichen, Adresse, Modus, Version, den Modulen von TS1 und
  TS2, dem Colour Code und den Zeiten der Anmeldung und des letzten Keep-alive. Sein
  Entfernen-Knopf wirft einen Repeater hinaus; der Repeater meldet sich von
  selbst wieder an.
- **Admin-Socket**: `ipsc_list` (die Repeater), `ipsc_drop` mit `id`; `status`
  enthält `ipsc_active`, `ipsc_version` und `ipsc_repeaters`, `tg_list` mit
  `"protocol": "ipsc"` die TG-Zuordnung. Eine Zeile hat neben den Feldern der
  Seite `colour_code` (was an den Repeater geht, 0–15; die Spalte CC der Seite)
  und `colour_code_source` (`learned`, `configured` oder `default`).
- **Hytera**: der Abschnitt "Hytera repeaters" listet ID, Rufzeichen, Adresse,
  Modus (`P2P` oder `HMTP`), Modell, Firmware, Sende- und Empfangsfrequenz, die
  Live-RSSI beider Slots, die Module von TS1 und TS2, den Colour Code und die Zeiten; sein
  Entfernen-Knopf wirft einen Repeater hinaus. Am Admin-Socket: `hytera_list`,
  `hytera_drop` mit `id`; `status` enthält `hytera_active`, `hytera_version`
  und `hytera_repeaters`, `tg_list` mit `"protocol": "hytera"` die
  TG-Zuordnung. Eine Zeile hat `id`, `callsign`, `ip`, `p2p_port`, `dmr_port`,
  `rdac_port` (das Portpaar des Masters für diesen Repeater, `Port+1+2i` und
  `Port+2+2i`), `since`,
  `last_keepalive`, `mode`, `model` (der Hardware-String bis zum ersten `-`),
  `hardware`, `firmware`, `serial`, `rdac_callsign`, `tx_mhz`, `rx_mhz` (3
  Nachkommastellen, leer wenn unbekannt), `rssi_ts1`, `rssi_ts2` (`"-71 dBm"`,
  leer wenn keine), `ts1`, `ts2`, `colour_code` (was an den Repeater geht,
  0–15; die Spalte CC der Seite) und `colour_code_source` (`learned`,
  `configured` oder `default`).

## Nicht unterstützt

- Daten an eine Gruppe und Positionen als Daten an eine ID, die keine Nummer von
  urfds `[APRS]` ist: urfd liest sie nicht. Die Position eines Funkgeräts im
  Embedded LC seiner Sprache (GPS Info LC) kommt in jedem Fall bei urfd an: in Last
  Heard und, mit urfds `[APRS]`-Upload, bei aprs.fi.
- XCMP/XNL, Verkehr zwischen den Repeatern (sie sehen nur den Master), IPv6.

## Herkunft

Der Protokollcode ist aus diesen Projekten portiert, GPLv3 oder neuer, wenn nicht anders angegeben.

| Projekt | Repository | Commit |
|---|---|---|
| RYSEN (IPSC und Hytera) | ShaYmez/RYSEN | 4af599c |
| DMRlink | n0mjs710/DMRlink | 1f50db2 |
| ipsc2hbp | n0mjs710/ipsc2hbp | b85edda |
| dmr_utils3 | n0mjs710/dmr_utils3 | 079d3e4 |
| dmrgo (IPSC call info und Datenpakete), MIT, © 2023-2026 Jacob McSwain | USA-RedDragon/dmrgo | v2.0.8 |
| ipsc2mmdvm (IPSC-Daten, Mitschnitte), MIT, © 2025-2026 Jacob McSwain | USA-RedDragon/ipsc2mmdvm | ccc0c69 |
| urfd-ng (`DMRMMDVMProtocol.cpp`, `DMRMMDVMClient.cpp`) | jcmerg/urfd-ng | c199d53 |
| urfd-ng (Trellis der Rate 3/4, `DmrData.cpp`) | jcmerg/urfd-ng | 0830d17 |

## Abweichungen von den Originalen

DMR-Codierung (`core/Bptc.cpp`, aus dmr_utils3 `bptc.py` und `rs129.py`):

- Embedded LC: `encode_emblc` aus dmr_utils3 nimmt Bit 24 des LC zweimal, wo das zweite Bit 25 ist. Die Portierung nimmt Bit 25, damit ein Embedded LC wieder zu sich selbst decodiert.
- `BptcDecodeLc` prüft die RS(12,9)-Parität des LC (mit beiden Masken) und schlägt bei Abweichung fehl; `decode_full_lc` prüft nichts.
- Der Selbsttest von `rs129.py` nennt für sein LC die Parität `da4d5a`; richtig ist `dad45a` (so der Kommentar in `bptc.py` und echter Verkehr), und damit rechnen die Tests.
- `BptcBuildBurst` codiert den Slot Type (Golay(20,8), `core/ColourCode.cpp`) für einen gegebenen Colour Code, 1 als Vorgabe; RYSENs `ipsc_voice.py` hat die beiden Slot Types von Colour Code 1 als Konstanten.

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
- Verschlüsselte Einzelrufe: das Privacy-Bit des Call-Info-Bytes (0x80, aus dmrgo) wird zum Privacy-Bit im LC des Headers und zum PI-Bit der EMB im DMRD, an denen urfd den Ruf ablehnt.
- Timer: Twisteds `callLater` wird zu `Poll(now)` / `NextDeadline()`. Jedes ausgehende Paket geht über den Sende-Callback, auch der HEAD, den RYSENs `handle_outbound` zurückgibt.
- Sendetakt: Ein Slot, der weniger als einen Slot zu spät hinausgeht, hält den Takt; der nächste ist 60 ms nach dem Soll-Zeitpunkt dieses Slots fällig. RYSEN zählt die 60 ms ab jedem verspäteten Callback, so summiert sich die Weckverspätung: Auf der Leitung kam rund alle 62 ms ein Burst, langsamer als eine Echtzeitquelle, und ein 40-s-Ruf verlor 15 Bursts an die Obergrenze des Ausgabepuffers. Nach einem Hänger von einem Slot oder mehr zählt er weiter ab jetzt und sendet nie überfällige Slots direkt hintereinander. Der Preis: Auf einen Slot, der L (unter 60 ms) zu spät hinausgeht, folgt der nächste nach 60 ms − L; ab 30 ms Verspätung rückt dieser Burst also um mehr als einen halben Slot vor (bis auf 1 ms bei 59 ms), was RYSEN mit Absicht vermeidet. Die Weckverspätung liegt normal bei 1–2 ms, und ein Repeater nimmt einen einzelnen frühen Burst als Jitter.
- Ausgabe-Lücken: Der erste leere 60-ms-Slot wartet bis zu einen Slot auf seinen Burst, bevor er als Stille hinausgeht; eine etwas langsamere Quelle oder ein im Netz verspäteter Burst verschiebt so den Takt. Fällt die Quelle weiter zurück (ihre Verzögerung springt um mehr als die gepufferten Slots plus diese Wartezeit: ein Hotspot im Mobilfunk, ein Hänger von tcd), gehen Stille-Slots hinaus, und der erste Burst danach verankert den Ruf neu: Er geht sofort in der nächsten Position auf der Leitung hinaus, der Takt zählt ab ihm, und die späteren Bursts folgen ihm mit einem Versatz zwischen ihrer DMRD-Superframe-Position und der auf der Leitung, sodass die Leitung weiter A..F durchläuft (ein Superframe mit Versatz trägt das Voice-LC als Embedded LC). Der Ruf bleibt ein Ruf (ein HEAD, eine Call-Seq), kein Burst geht verloren; die Stille-Slots bleiben darin, und die Verzögerung bleibt erhöht. Der Ruf endet nur mit urfds TERM oder nach 1,6 s ohne jeden Burst (urfds Stream-Timeout) mit einem synthetisierten TERM. RYSEN sendet sofort Stille, lässt einen verspäteten Burst vorn in der Warteschlange stehen, wo er alle späteren aufhält, und beendet den Ruf nach `MAX_SYNTH_BURSTS` (6) Stille-Slots: Bei einem Verzögerungssprung von mehr als etwa 120 ms oder einer etwas langsamen Quelle riss der Ruf ab und verlor Audio.
- Ein Voice-Header- oder Terminator-DMRD, dessen LC die RS(12,9)-Prüfung nicht besteht, geht mit dem LC aus Quelle und Ziel hinaus.
- Colour Code: RYSEN und ipsc2hbp senden Colour Code 1 (das Slot-Type-Byte `0x11`/`0x12` nach der RS-Parität von Header und Terminator, das EMB-Byte der Bursts B bis F aus der Tabelle von Colour Code 1) und lesen keinen. Hier gehen Slot-Type-Byte und EMB-Byte auf dem Colour Code der Sitzung hinaus, je ausgehendem Stream festgehalten, und der Übersetzer meldet den Colour Code eines sauberen eingehenden Felds: ein Header oder Terminator, dessen Datentyp passt und dessen LC die RS(12,9)-Prüfung besteht, oder das EMB-Byte eines Bursts B bis F an bekannter Superframe-Position mit PI 0, dem LCSS dieser Position und nicht ganz null. Die AMBE-Bits und das DMRD Richtung urfd bleiben wie bisher.
- Nicht portierte RYSEN-Tests, weil sie RYSENs eigene Ansagen und Aliase betreffen: `encode_reflector_private_speech`, `reflector_session_drops_stale_talker_alias`, `encode_skips_alias_when_repeater_opts_out`, `begin_reflector_encode_session_keeps_call_seq`.

IPSC-Master (`ipsc/IpscMaster.cpp`, aus RYSEN `ipsc_master.py` und der Sitzungszuordnung von `ipsc_proxy.py`):

- Sterntopologie: die Repeater sehen einander nicht. `MASTER_REG_REPLY` meldet einen Peer (den Master), und jedes `PEER_LIST_REPLY` enthält nur den eigenen Eintrag des anfragenden Repeaters, wo RYSEN alle angemeldeten Peers zählt und aufführt.
- Ein Socket, Sitzungen nach Peer-ID, jede mit eigenem Sprachübersetzer: Sprache von urfd für einen Repeater geht nur an diesen Repeater (`ipsc_proxy.py` hatte einen Master-Prozess je Repeater; RYSEN sendet an alle Peers). Ein Paket zählt für eine Sitzung nur, wenn es von deren IP kommt.
- NAT-Rebind: eine erneute Anmeldung mit gleicher ID von gleicher IP und neuem Port übernimmt den Port und behält die Sitzung. Eine erneute Anmeldung von anderer IP wird abgelehnt, wie bei RYSEN.
- Der Port Richtung Repeater folgt dem Quellport jedes authentifizierten Pakets von der IP der Sitzung, wie in `ipsc_proxy.py`; ein NAT-Rebind braucht so keine neue Anmeldung. Ein Repeater, dessen öffentliche IP wechselt, wird abgelehnt, bis seine alte Sitzung abgelaufen ist.
- Keep-alive, `MASTER_ALIVE_REQ`, `PEER_LIST_REQ` und `DE_REG_REQ` gelten nur von der IP der Sitzung (RYSEN prüft bei Alive und Abmeldung nur die ID).
- Keine Proxy-Nachrichten (`PRIN`/`PRCL`), kein Selfcare, keine ACL-Dateien und kein `send_config`; `AllowedIds` und `AllowedIps` der Konfiguration ersetzen die ACLs. XCMP/XNL und unbekannte Opcodes werden verworfen.
- Daten (`ipsc/IpscData.cpp`; RYSEN verwirft sie) folgen dmrgo und ipsc2mmdvm: die Pakete der Opcodes 0x84 (privat) und 0x83 (an eine Gruppe) mit den Burst-Typen 3, 6, 7 und 8, das Ende-Flag am letzten Block, den der Header ankündigt, das 0x13-Paket, wenn ein Ruf abbricht, und die Wartezeiten nach Sprache und Daten. Das RSSI-Feld geht als 0 hinaus. Die Flags des Masters haben das Daten-Bit, solange `[Private]` von urfd an ist.
- `Reconfigure` ändert Zulassungslisten, Timeout, Talker-Alias-Schalter und Schlüssel auf einmal; nicht mehr zugelassene Sitzungen werden entfernt. Eine geänderte Master-ID entfernt jede Sitzung (Grund `reconfigured`), damit kein Repeater zwei Master-IDs sieht; die Repeater melden sich neu an. Eine geänderte Zeitschlitz-Regel gilt nur für neue Sitzungen.
- `Drop` beendet eine Sitzung auf Wunsch des Admins; RYSEN hat keinen solchen Befehl.
- Colour Code: jede Sitzung lernt den Colour Code des Repeaters aus seinen sauberen Feldern (ein Header oder Terminator setzt den ersten Wert sofort, ein EMB nur, wenn das nächste saubere Feld übereinstimmt; ein Wechsel bei zwei aufeinanderfolgenden Feldern, einmal protokolliert) und sendet darauf; `[IPSC] ColourCode` gilt bis dahin, und `ColourCode<id>` schlägt einen gelernten. RYSEN sendet jedem Repeater Colour Code 1.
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
- Der Ablauf des dynamischen Moduls ist der eigene des Plugins (`DynamicTimeout` aus `[IPSC]` bzw. `[Hytera]`); der von MMDVM ist eine Klassenvariable, die urfds Hotspots teilen. Der Client jedes Repeaters gibt ihn urfd über `DynamicTimeout()` weiter, sodass urfds Ablaufprüfung und Dashboard ihn verwenden.
- Das Plugin meldet DMR als Codec (`GetCodec()`); urfd leitet es wie seine DMR-Protokolle: es bekommt nur DMR-Streams, auf transcodierten Modulen die transcodierten.
- Die Frames der Warteschlange gehen als DMRD-Sätze über das Hersteller-Protokoll hinaus, nach der Client-Sperre, statt als Datagramme an die Hotspots.
- Die Codierung der DMRD-Frames und die Einzelrufe sind urfds eigene (`CDmrPrivateProtocol`, `reflector/DmrPrivate.h`). Ein Repeater wird außer nach seiner Adresse nach seiner ID gefunden, und was an einen Repeater geht, wartet, bis das Hersteller-Protokoll seine eigenen Aufrufe beendet hat.
- Der Teil von MMDVMs Task nach dem Empfang (Timeouts von Streams und wartenden Rufen, Link-TGs, TG-Lebensdauer, dynamische Module) ist `TaskDmr()`, das der Task des Hersteller-Protokolls aufruft.
- Das Einlesen der Listen und Optionen eines Abschnitts (`AllowedIds`, `AllowedIps`, `Repeater<id>`) liegt ohne urfd in `core/RepeaterConfig`, für beide Plugins.
- Die Schlüssel, die `[IPSC]` und `[Hytera]` teilen, liest `CRepeaterIni` (`core/RepeaterIni`), an einer Stelle für beide Abschnitte.
- Ein konfiguriertes Rufzeichen (`Callsign<id>`) und das eigene eines Repeaters (Hytera RDAC), beide geprüft von `RepeaterCallsignFromVendor`, gehen der DMR-ID-Datenbank vor; MMDVM hat nur die Datenbank.
- `AddRepeater` nimmt das erste der beiden und erneuert es bei jedem Aufruf; ein geändertes Rufzeichen ersetzt den Client (Streams geschlossen, Slots und Info bleiben). Die Herstellerschicht übergibt immer das zuletzt bekannte, denn ein leeres löscht es.
- `RepeaterCallsign` ist ein Member, mit diesen Rufzeichen der Repeater in einer Map unter einem Mutex, da Task-Thread und Admin-Socket sie beide lesen.

Hytera (`hytera/`, aus RYSEN `hytera_const.py`, `hytera_master.py`, `hytera_proxy.py`, `hytera_rdac_meta.py` und `hytera_voice.py`):

- Ein Master bedient viele Repeater auf einem P2P-Port, Sitzungen nach der IP des Repeaters, jede mit einem eigenen Paar aus DMR- und RDAC-Port aus einem Vorrat von `MaxRepeaters` (RYSEN: ein Proxy-Prozess mit internen Slots). Es gibt keine `PRIN`/`PRCL`-Proxy-Steuerung und keinen Proxy-Prozess.
- HMTP auf dem gemeinsamen P2P-Port: RYSEN betreibt einen HR1065 ohne RDAC mit einem direkten Abschnitt auf dem festen Tripel 50000/50001/50002. Hier nutzt er den gemeinsamen P2P-Port für seine HMTP-Sprache, seine ID kommt aus der `Identity`-Zeile, und er bekommt trotzdem ein Paar aus dem Vorrat, wenn er DMR-/RDAC-Dienst anfragt.
- `Identity<id>`-Zeilen ersetzen `HYTERA_REPEATER_ID`, `HMTP_MODE` und `RDAC_DISCOVERY` der direkten Abschnitte von RYSEN.
- Jedes Datagramm von der IP einer Sitzung hält die Sitzung am Leben (RYSENs `_touch_hytera_peer` nur bei einem Teil der Pakete).
- DMR- und RDAC-Port eines Paars antworten nur der IP der Sitzung, der das Paar gehört (RYSEN beantwortet jedes 00 mit 41).
- Ein abgelehnter Repeater wird einmal je Quell-IP protokolliert, ein voller Vorrat einmal, bis wieder ein Paar frei ist (ein abgelehnter Repeater versucht es alle paar Sekunden).
- Wie lange nach einer Dienst-Aushandlung die zweite Anmeldung noch als erwartete Folge gilt, ist `IDENTITY_WAIT_S` (10 s, RYSEN: eine wörtliche 10).
- Eine erneute Anmeldung bekommt einen frischen RDAC-Zustand: der Transaktionszähler beginnt wieder bei seiner ersten Abfragenummer, und keine Repeater-ID der alten Sitzung bleibt (RYSEN setzt nur Schritt und Metadaten zurück).
- Ein RDAC-Austausch, der innerhalb der Wartezeit keine ID gebracht hat, beginnt mit dem nächsten 00 neu (RYSEN erst bei einer neuen Anmeldung).
- Ein RSSI-Wert NaN gilt als kein Messwert (RYSEN wirft einen Fehler).
- In RDAC-Schritt 3 geht nichts hinaus, bevor der Master die ID geprüft hat (RYSEN sendet `RDAC_STEP3_REQUEST`, bevor es einen abgelehnten Peer entfernt).
- Sprache, bevor die Repeater-ID bekannt ist, wird vor der Übersetzung verworfen, damit kein Stream ohne ID öffnet, und einmal je Sitzung protokolliert (RYSEN übersetzt zuerst und warnt einmal je Master).
- Keine ACL-Prüfungen bei Sprache: urfds Gatekeeper und `BlockProtocols` entscheiden. Ein Einzelruf geht wie bei IPSC an den Kern.
- Daten, private und an eine Gruppe, haben einen eigenen Übersetzer (`hytera/HyteraData.cpp`), damit ein Datenburst Stream, Ruf und Sequenz der Sprache auf dem Slot nicht berührt. Ein Header nach Blöcken und eine Pause von 1,6 s beginnen einen neuen Stream, nicht nur eine Präambel. Der erste Burst einer Nachricht an den Repeater geht sofort hinaus, egal von welchem Typ, der Slot ist bis 1,6 s nach dem letzten belegt, und ein Ruf, der vorher beginnt, geht hinter der Nachricht hinaus; RYSEN belegt ihn dauerhaft und verwirft den Header eines solchen Rufs. Ausgehend gibt urfd einer Nachricht eine Stream-ID: RYSENs Zusammenfügen von Streams entfällt. Unbekannte Sprachpakete gehen nur an `Debug`, ohne JSONL-Mitschnittdatei; Wake-up- und Hytera-Sync-Bursts, Duplikate und ein Terminator ohne seinen Stream bleiben still.
- Gesprächsgrenze eingehend: ein Sprung der Leitungs-Sequenz um mehr als `INBOUND_SEQ_GAP` (50) Pakete in eine der Richtungen beendet den Ruf auf diesem Slot (RYSEN vergleicht nur auf Gleichheit). Ein Header nach Sprache desselben Rufs oder nach einer solchen Lücke öffnet einen neuen Stream.
- Late Entry: ein Sprach-Burst ohne den offenen Stream seines Rufs öffnet einen neuen Stream (RYSEN verwirft ihn). Ausgehend gibt es keinen Late Join (urfd hat kein solches Signal): ein Stream ohne seinen Header nimmt den Weg ohne Header.
- Ausgabe-Lücke: RYSEN beendet nie einen ausgehenden Ruf, der seinen Terminator verloren hat. Nach 1,6 s ohne DMRD auf dem Slot (urfds Stream-Timeout) tastet ein synthetisierter Terminator den Repeater sofort ab, und der Slot des Pacers beginnt neu.
- Colour Code: RYSEN liest keinen und sendet Colour Code 1 (urfds Bursts unverändert, `11 11` im Mediafeld an Offset 20). Hier lernt der Master den Colour Code des Repeaters aus den Slot Types seiner Header und Terminatoren und den EMBs seiner Sprach-Bursts B bis F (nur Felder ohne Bitfehler, die nicht ganz null sind; ein Wechsel braucht zwei aufeinanderfolgende Felder) und schreibt ihn in alles, was er sendet: den Slot Type von Header und Terminator (Golay(20,8) neu codiert), den EMB der Bursts B bis F (QR(16,7), PI und LCSS bleiben; ein nicht korrigierbarer EMB bekommt PI 0 und das LCSS seiner Position), das Feld an Offset 20 (der Colour Code in jedem Nibble, wie die Mitschnitte zeigen: `11 11` beim Colour Code 1 des RD985, `55 55` bei der 5 des HR1065). Die AMBE-Bits bleiben; ein Ruf behält den Colour Code, mit dem er begann. Bis ein Feld ohne Bitfehler angekommen ist, gilt `ColourCode`; `CC<n>` einer `Identity`-Zeile schlägt den gelernten. Terminatoren behalten das Nullfeld von RYSEN an Offset 20.
- Embedded LC ausgehend: Ein Superframe, dessen Burst B kein Embedded LC trägt (urfd lässt jeden zweiten Superframe so, damit MMDVMHost ihn füllt), bekommt in den Bursts B bis E den Voice LC, mit dem EMB des Colour Codes des Repeaters, damit ein spät einsteigendes Funkgerät den Ruf erfährt. Ein Superframe mit einem Embedded LC von urfd (sein Talker Alias, ein GPS-LC) geht unverändert hinaus. RYSEN gibt den Burst unverändert weiter; seine Homebrew-Quellen tragen den LC von MMDVMHost.
- Pacer: das Argument `jitter_depth` von `enqueue` entfällt (RYSEN nutzt es nur für Late Join). Eine volle Warteschlange verwirft nur Sprachbursts, nie Daten, einen Sprach-Header oder einen Terminator. Daten haben ein eigenes Limit: mehr als 256 Bursts auf einem Slot werden abgelehnt. Es gibt keinen Reactor: `Enqueue` und `Poll` bekommen die Uhrzeit.
- `Drop` (der Entfernen-Knopf des Admins) und `Reconfigure` (ein Reload: Zulassungslisten, Timeout, Identitäten) haben kein Gegenstück in RYSEN, das seine Konfiguration einmal liest.
- Das RDAC-Rufzeichen des Repeaters ist, wenn `Callsign<id>` kein anderes nennt, sein urfd-Rufzeichen vor der DMR-ID-Datenbank, und der Gatekeeper prüft es.
- Nicht portierte RYSEN-Tests: die SMS-Tests zu zusammengefügten Streams und zu RYSENs Protokollausgabe (`obp_sms_*`, `hotspot_sms_*`, `trace_skips_voice_hex_and_logs_sms`; die übrigen stehen in `tests/t_hytera_data.cpp` und `tests/t_hytera_master.cpp`), die Late-Join-Tests (`midstream_join_*`, `midstream_join_replaces_stale_queue_and_buffers_three_bursts`), die Proxy-Steuerungs- und Selfcare-Tests, die Isolate- und Explicit-Triple-Tests aus `test_hytera_proxy.py` und die Nur-Gruppen-Sperre von `encode_group`. Aus `voice_without_header_is_dropped` wurde `voice_without_header_opens_late_entry_stream`.

## Marken

Motorola, MOTOTRBO und IP Site Connect sind Marken der Motorola Trademark
Holdings, LLC. Hytera, IP Multi-Site Connect und die Repeater-Modelle RD985,
RD625 und HR1065 sind Marken der Hytera Communications Corporation Limited. Die
Namen sagen nur, mit welchen Geräten die Plugins arbeiten. Dieses
Projekt ist mit keinem der beiden Unternehmen verbunden und wird von ihnen
weder empfohlen noch unterstützt.

## Lizenz

GPLv3 oder neuer, siehe LICENSE.
