# Switch 2 Waker (Switch2Wake)

**Wake a Nintendo Switch 2 from Home Assistant – with a ~€20 ESP32-S3 board.**

Original Switch Pro Controllers can't wake the Switch 2 from sleep. This firmware turns an
ESP32-S3 board into a tiny "waker": it pairs with the Switch 2 as a Pro Controller, wakes the
console on a button press, from Home Assistant or by voice, and disconnects right away so your
real controllers keep player 1. The AMOLED display shows the time or any Home Assistant values.

![Display screens](docs/images/display-uebersicht.png)

> The firmware UI is in German. 🇩🇪 Full documentation: [README.md](README.md)

## Features

- Wake the Switch 2 from sleep – board button, Home Assistant, voice assistant, web UI
- Home Assistant MQTT auto-discovery (buttons, status sensor, settings)
- No coding needed: flash in the browser, set up Wi-Fi from your phone
- 4 display tiles fed via MQTT, or a big clock
- Frees the controller slot right after waking
- Built-in diagnostics: Wi-Fi errors and reset reasons on screen, log page in the browser

## Hardware

- **Tested:** LilyGO T-Display-S3 AMOLED 1.91" (RM67162, non-touch)
- **Should work:** touch version (don't turn off the green LED – GPIO38 powers the display there)
- **Does not work:** classic ESP32 (WROOM-32), ESP32-C6/H2/C2 – the Switch 2 requires a 5 ms
  BLE connection interval, which only ESP32-S3/C3 support (ESP-IDF ≥ 6.1)
- 5 V / ≥ 1 A USB power supply

## Quick start

1. **Flash:** one-click installer at <https://fruitsmart.github.io/switch2-wake/docs/flash/>
   (Chrome/Edge), or <https://web.esphome.io> → Connect → Install → `switch2wake-factory.bin`
   from the [releases](../../releases). Or `esptool --chip esp32s3 write-flash 0x0 switch2wake-factory.bin`.
2. **Wi-Fi:** connect your phone to the open network **"Switch2Wake-Setup"**, open
   **192.168.4.1**, choose your 2.4 GHz network and enter MQTT broker details. (Improv Serial
   via web.esphome.io works too.)
3. **Pair once:** place the board close to the Switch, press "Neu koppeln" (re-pair) in the web
   UI or hold the board button for 3 s, then open **Controllers › Change Grip/Order** on the
   Switch. The board connects, presses L+R and disconnects again.
4. **Test:** put the Switch to sleep with a *short* press of the power button (not "Power Off"),
   wait 10 s, press "Aufwecken" (wake).

## Home Assistant

The device "Switch 2 Wecker" appears automatically with a wake button, a pairing button, a
status sensor (`bereit` = ready, `weckt` = waking, `geweckt` = woken, `fehlgeschlagen` = failed,
…), display brightness, green LED switch and a last-reset diagnostic sensor.

Display tiles: publish (retained) to `switch2wake/tile/1` … `/4`:

```json
{"title": "PV power", "value": "3.24 kW", "color": "#f5b301"}
```

Examples: [`homeassistant/`](homeassistant/).

## How it works

- Switch 2 controllers use a proprietary BLE GATT protocol with custom pairing. The emulation
  comes from [espp/switch2_pro](https://github.com/esp-cpp/espp/tree/main/components/switch2_pro).
- Waking = a BLE advertisement carrying the bonded console's address plus a "button pressed"
  flag; the console wakes up and connects at a 5 ms interval.
- **Wi-Fi and BLE share one antenna.** With Wi-Fi active, pairing and waking were unreliable,
  so the firmware pauses Wi-Fi while talking to the Switch (a few seconds when waking, up to
  2 minutes when pairing).

## Building

ESP-IDF v6.1+, all dependencies vendored under `components/`:

```bash
idf.py set-target esp32s3 && idf.py build flash monitor
```

Optional `main/secrets.h` (see `main/secrets.h.example`) for default Wi-Fi/MQTT – never commit it.

## Legal

Not affiliated with or endorsed by Nintendo. "Nintendo Switch" is a trademark of Nintendo,
used descriptively. No copy protection is circumvented; this project only provides
interoperability for an accessory. Experimental – a Switch system update may break it at any
time. Use at your own risk. The web UI has no password; use on trusted networks only.

## Credits & license

espp by William Emfinger / esp-cpp (MIT), esp-nimble-cpp (Apache-2.0), ESP-IDF & esp-mqtt by
Espressif (Apache-2.0), LilyGO (MIT), Inter font (SIL OFL 1.1). See
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). This project: [MIT](LICENSE).
