# Switch 2 Wecker (Switch2Wake)

**Nintendo Switch 2 aus Home Assistant aufwecken – mit einem ESP32-S3 für rund 20 €.**

Die alten Pro Controller der ersten Switch können die Switch 2 nicht aus dem Standby holen.
Dieses Projekt macht aus einem ESP32-S3-Board einen kleinen „Wecker“: Er meldet sich bei der
Switch 2 als Pro Controller an, weckt sie auf Knopfdruck, per Home Assistant oder per
Sprachbefehl und gibt danach sofort wieder frei, damit deine echten Controller Spieler 1
bleiben. Auf dem AMOLED-Display stehen nebenbei Uhrzeit oder beliebige Werte aus Home
Assistant.

![Display-Ansichten](docs/images/display-uebersicht.png)

> 🇬🇧 English version: [README.en.md](README.en.md)

---

## Inhalt

- [Funktionen](#funktionen)
- [Hardware](#hardware)
- [Schnellstart](#schnellstart)
- [Home Assistant](#home-assistant)
- [Display-Kacheln](#display-kacheln)
- [Tasten](#tasten)
- [Platzierung und Reichweite](#platzierung-und-reichweite)
- [Fehlersuche](#fehlersuche)
- [So funktioniert es](#so-funktioniert-es)
- [Selbst bauen](#selbst-bauen)
- [Rechtliches und Haftung](#rechtliches-und-haftung)
- [Danksagung](#danksagung)

---

## Funktionen

- **Switch 2 aufwecken** aus dem Standby – Taste am Board, Home Assistant, Sprachassistent,
  Weboberfläche
- **Home-Assistant-Auto-Discovery** über MQTT: Gerät erscheint automatisch mit Buttons,
  Status-Sensor und Einstellungen
- **Einrichtung ohne Programmieren:** Firmware im Browser flashen, WLAN per Handy einrichten
- **Display mit 4 Kacheln** (PV-Leistung, Akku, Spielzeit, Temperatur … alles, was HA kennt)
  oder große Uhr
- **Gibt den Controller-Platz sofort frei** – das Board trennt sich nach dem Wecken
- **Fehlerdiagnose eingebaut:** Display zeigt WLAN-Probleme und Neustart-Gründe, Protokoll im
  Browser
- Schutz gegen Einbrennen (Bild verschiebt sich alle 5 Minuten leicht), Helligkeit per HA

## Hardware

| | |
|---|---|
| **Getestet** | LilyGO **T-Display-S3 AMOLED 1,91"** (RM67162, Version ohne Touch) |
| **Sollte gehen** | T-Display-S3 AMOLED mit Touch (grüne LED dann nicht ausschalten!) |
| **Geht nicht** | klassischer ESP32 (WROOM-32), ESP32-C6/H2/C2 – siehe [So funktioniert es](#so-funktioniert-es) |
| **Strom** | USB-Netzteil 5 V / ≥ 1 A, kurzes gutes Kabel. Nicht den USB-Port des Fernsehers. |
| **Gehäuse** | Offizielles LilyGO-Gehäuse (STL) im [LilyGO-Repository](https://github.com/Xinyuan-LilyGO/T-Display-S3-AMOLED/tree/main/3D_File) |

Ein Akkubetrieb ist technisch möglich, aber nicht sinnvoll: WLAN + Bluetooth + Display ziehen
dauerhaft ca. 80–120 mA.

## Schnellstart

### 1. Firmware flashen

**Variante A – direkt im Browser (Chrome/Edge):**

1. Board per USB-C an den PC.
2. <https://web.esphome.io> öffnen → **Connect** → Port wählen.
   Kein Port zu sehen? BOOT gedrückt halten, kurz RST drücken, BOOT loslassen.
3. **Install** → `switch2wake-factory.bin` aus den
   [Releases](../../releases) auswählen.
   „Erase device“ nur beim allerersten Mal anhaken – sonst gehen Einstellungen und Kopplung
   verloren.

**Variante B – Ein-Klick-Seite:** Wenn GitHub Pages für dieses Repository aktiviert ist
(Quelle: Ordner `/docs`), gibt es unter `https://<benutzer>.github.io/<repo>/flash/` eine
Installationsseite mit einem einzigen „Installieren“-Knopf (ESP Web Tools).

**Variante C – Kommandozeile:**

```bash
esptool --chip esp32s3 write-flash 0x0 switch2wake-factory.bin
```

### 2. WLAN einrichten

Nach dem ersten Start öffnet das Board das offene WLAN **„Switch2Wake-Setup“**.
Mit dem Handy verbinden → im Browser **192.168.4.1** öffnen → WLAN auswählen, Passwort
eingeben, MQTT-Daten eintragen → Speichern.

Alternativ in web.esphome.io **„Configure Wi-Fi“** (Improv Serial).

> Nur **2,4-GHz-WLAN**. Klappt die Verbindung nicht, zeigt das Display den Grund
> („Passwort falsch?“, „Netz nicht gefunden“ …). Ist das WLAN länger als 1 Minute weg,
> startet das Einrichtungs-WLAN von selbst wieder.

### 3. MQTT

Du brauchst einen MQTT-Broker (z. B. das Home-Assistant-Add-on *Mosquitto*) und die
MQTT-Integration in HA. Host, Port, Benutzer und Passwort trägst du auf der Weboberfläche des
Boards ein (`http://<IP-des-Boards>`, die IP steht auf dem Display).

<img src="docs/images/weboberflaeche.png" alt="Weboberfläche" width="320">

### 4. Einmalig mit der Switch koppeln

1. Board **nah an die Switch** legen (beim Koppeln ein, zwei Meter).
2. Kopplungsmodus starten: Weboberfläche **„Neu koppeln“**, in HA **„Controller koppeln“**
   oder Taste am Board 3 s halten. Das WLAN pausiert dabei bis zu 2 Minuten (siehe unten).
3. Auf der Switch 2: **Controller › Griff/Reihenfolge ändern** öffnen und warten.
   Das Board taucht als Pro Controller auf, drückt selbst L+R und trennt sich nach ein paar
   Sekunden wieder. Eine Reihenfolge musst du nicht einstellen.
4. Display zeigt „Switch ist an ✓“ und danach „bereit“ – fertig. Die Kopplung bleibt auch
   nach Stromausfall gespeichert.

### 5. Testen

Switch mit **kurzem** Druck auf die Power-Taste in den Standby schicken (nicht „Ausschalten“
– aus dem komplett ausgeschalteten Zustand kann kein Controller wecken), 10 s warten,
dann „Aufwecken“.

## Home Assistant

Das Gerät **„Switch 2 Wecker“** erscheint automatisch mit:

| Entität | Funktion |
|---|---|
| `button.switch_2_wecker_aufwecken` | Switch aufwecken |
| `button.switch_2_wecker_controller_koppeln` | Kopplungsmodus (2 min) |
| `sensor.switch_2_wecker_status` | `bereit`, `weckt`, `verbunden`, `geweckt`, `fehlgeschlagen`, `koppeln`, `nicht_gekoppelt` |
| `number.switch_2_wecker_display_helligkeit` | 0–255 (0 = Display aus) |
| `switch.switch_2_wecker_grune_led` | grüne LED am Board |
| `sensor.switch_2_wecker_letzter_neustart` | Diagnose: Grund des letzten Neustarts |

Die genauen Entitäts-IDs können je nach HA-Sprache leicht abweichen.

**Sprachsteuerung:** Den Button für Assist freigeben (Einstellungen → Sprachassistenten →
Entitäten freigeben), dann reicht z. B. „Drücke Switch 2 Wecker aufwecken“ – oder ein Skript
„Switch einschalten“ anlegen, siehe [`homeassistant/skript-sprachsteuerung.yaml`](homeassistant/skript-sprachsteuerung.yaml).

**Weitere Beispiele** im Ordner [`homeassistant/`](homeassistant/):

- `kacheln.yaml` – Werte aus HA aufs Display schicken
- `display-nachts-aus.yaml` – Display nachts ausschalten
- `display-folgt-switch.yaml` – Display nur an, solange die Switch läuft
  (über die Integration *Nintendo Switch Parental Controls*)

## Display-Kacheln

Vier Kacheln, befüllbar per MQTT (retained):

```
Topic:   switch2wake/tile/1 … switch2wake/tile/4
Payload: {"title": "PV-Leistung", "value": "3,24 kW", "color": "#f5b301"}
```

- `color` ist optional (Farbe des Werts).
- Reiner Text als Payload setzt nur den Wert, ein leerer Payload leert die Kachel.
- Ist keine Kachel gesetzt, zeigt das Display eine große Uhr mit Datum.
- Zu lange Werte werden automatisch kleiner geschrieben oder mit „…“ gekürzt.

## Tasten

| Taste | kurz | lang |
|---|---|---|
| GPIO0 („BOOT“, oft unbeschriftet) | Switch wecken | 3 s: Kopplungsmodus |
| GPIO21 (nur Board ohne Touch) | Kopplungsmodus | 2 s: Info (IP, MAC, Version) |
| RST (falls vorhanden) | Neustart | – |

## Platzierung und Reichweite

Wecken läuft über Bluetooth Low Energy. Im Standby lauscht die Switch nur sparsam – das Board
sollte deshalb **im selben Raum, möglichst mit freier Sicht und wenige Meter entfernt** liegen.
Gut: vorne auf dem Sideboard neben dem Dock, Display Richtung Sofa. Schlecht: hinter dem
Fernseher, im geschlossenen Schrank, hinter Metall.

Klappt das Koppeln nur nah dran, gilt das fürs Wecken erst recht.

## Fehlersuche

| Problem | Lösung |
|---|---|
| Display bleibt dunkel / geht nach kurzer Zeit aus | Netzteil/Kabel tauschen. Nach einem Neustart zeigt das Display 30 s lang den Grund („Unterspannung“, „Absturz“ …). |
| „Kein WLAN“ | Grund steht im Display. Nur 2,4 GHz. Nach 1 Minute startet „Switch2Wake-Setup“ (192.168.4.1). |
| Kopplung: Switch findet das Board nicht | Näher ran. Display zeigt, ob die Switch verbunden ist („Kopplung läuft…“). |
| Taste drücken bewirkt nichts | Noch nicht gekoppelt – Display zeigt dann einen Hinweis. |
| „Keine Antwort“ beim Wecken | Switch wirklich im Standby (nicht ausgeschaltet)? Board näher an die Switch. |
| HA zeigt das Gerät kurz „nicht verfügbar“ | Normal beim Koppeln/Wecken – das WLAN pausiert. |
| Genauere Infos | Weboberfläche → **Protokoll** (`http://<IP>/log`) |

## So funktioniert es

- Die Switch 2 nutzt für ihre Controller ein eigenes Bluetooth-LE-Protokoll (kein HID) mit
  eigenem Pairing. Die Emulation stammt aus der Komponente
  [espp/switch2_pro](https://github.com/esp-cpp/espp/tree/main/components/switch2_pro).
- Beim Wecken sendet das Board eine Bluetooth-Werbung mit der Adresse der gekoppelten Konsole
  und einem „Taste gedrückt“-Flag. Die Switch wacht auf und verbindet sich.
- Die Switch verlangt dabei **5-ms-Verbindungsintervalle** – unterhalb des
  Bluetooth-Standards. Das können nur ESP32-S3/-C3 mit ESP-IDF ≥ 6.1
  (`CONFIG_BT_CTRL_BLE_MIN_CONN_INTERVAL_ENABLE`). Deshalb funktionieren ältere ESP32 nicht.
- **WLAN und Bluetooth teilen sich die Antenne.** Mit aktivem WLAN klappten Koppeln und Wecken
  nicht zuverlässig. Das Board pausiert deshalb das WLAN, solange es mit der Switch spricht
  (beim Wecken wenige Sekunden, beim Koppeln bis zu 2 Minuten).
- Nach dem Wecken trennt sich das Board nach 3 Sekunden, damit es keinen Spielerplatz belegt.

## Selbst bauen

Voraussetzung: **ESP-IDF v6.1** oder neuer. Alle Abhängigkeiten liegen unter `components/`,
der Component Manager wird nicht gebraucht.

```bash
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Optional `main/secrets.h` aus `main/secrets.h.example` anlegen, um WLAN/MQTT fest
voreinzustellen (Datei steht in `.gitignore` – **niemals committen**).

Eine GitHub Action (`.github/workflows/build.yml`) baut die Firmware bei jedem Push und hängt
sie bei Tags (`v*`) an das Release.

Projektstruktur:

```
main/            Firmware (main.cpp: Switch-Logik, net.cpp: WLAN/MQTT/Web, display.cpp: AMOLED + UI)
components/      espp (switch2_pro u. a.), esp-nimble-cpp, esp-mqtt – mit Lizenzen
tools/           gen_font.py – erzeugt die Display-Schriften aus Inter
homeassistant/   YAML-Beispiele
docs/            Bilder, Flash-Seite (ESP Web Tools)
```

## Rechtliches und Haftung

- **Kein offizielles Nintendo-Produkt.** Dieses Projekt steht in keiner Verbindung zu
  Nintendo. „Nintendo Switch“ und „Nintendo Switch 2“ sind Marken von Nintendo und werden
  hier nur beschreibend verwendet.
- Das Projekt umgeht **keinen Kopierschutz** und ermöglicht keine Raubkopien. Es stellt
  lediglich die Kompatibilität eines Zubehörgeräts her (Interoperabilität).
- Das Controller-Protokoll wurde von den Autoren von espp per Reverse Engineering
  dokumentiert und ist dort öffentlich verfügbar.
- **Experimentell:** Ein Firmware-Update der Switch kann die Funktion jederzeit beenden.
- Nutzung auf eigene Gefahr, ohne Gewähr (siehe Lizenz).
- Die Weboberfläche hat kein Passwort – nur im Heimnetz betreiben.

## Danksagung

- [William Emfinger / esp-cpp – espp](https://github.com/esp-cpp/espp) für die
  Switch-2-Pro-Controller-Emulation, ohne die dieses Projekt nicht möglich wäre
- [h2zero – esp-nimble-cpp](https://github.com/h2zero/esp-nimble-cpp)
- [Espressif – ESP-IDF und esp-mqtt](https://github.com/espressif)
- [LilyGO](https://github.com/Xinyuan-LilyGO/T-Display-S3-AMOLED) für Init-Sequenz und Gehäuse
- [Inter](https://rsms.me/inter/) von Rasmus Andersson (Schrift im Display)

Alle Lizenzen: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)

## Lizenz

[MIT](LICENSE)
