# Changelog

## 1.4.0
- Grüne LED (GPIO38) schaltbar über HA (`switch`) und Weboberfläche; Voreinstellung über
  `DEFAULT_LED_ON` in `secrets.h`.

## 1.3.x
- WLAN pausiert beim Koppeln und Wecken (WLAN und Bluetooth teilen sich die Antenne).
- Kein automatischer Kopplungsmodus beim ersten Start.
- Display zeigt beim Koppeln, ob die Switch verbunden ist.
- Tasten: GPIO0 kurz = wecken, 3 s = koppeln; GPIO21 kurz = koppeln, 2 s = Info.
- Protokoll-Seite `/log` (letzte ~12 KB Log im RAM).
- Optionale Voreinstellungen für WLAN/MQTT über `main/secrets.h`.

## 1.2.x
- Konsole auf UART statt USB – läuft jetzt auch an Netzteilen ohne Computer.
- Neustart-Grund auf dem Display, als HA-Sensor und auf der Weboberfläche.
- Bluetooth und WLAN starten nacheinander, WLAN-Sendeleistung 15 dBm.
- Hinweis auf dem Display, wenn ohne Kopplung geweckt werden soll.

## 1.1.0
- WLAN-Zugangsdaten werden erst nach erfolgreicher Verbindung gespeichert.
- Improv: bis zu 30 s Verbindungsversuch statt Abbruch beim ersten Fehler; WLAN-Suche
  funktioniert auch während Verbindungsversuchen.
- Einrichtungs-WLAN „Switch2Wake-Setup“ (192.168.4.1).
- Display zeigt den Grund, warum das WLAN nicht klappt.

## 1.0.0
- Erste Version: Switch-2-Pro-Controller-Emulation (espp), Wecken, MQTT mit HA-Discovery,
  AMOLED-Display mit Kacheln und Uhr, Weboberfläche, Improv Serial.
