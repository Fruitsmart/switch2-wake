# Third-party notices

| Komponente | Ordner | Lizenz | Quelle |
|---|---|---|---|
| espp (switch2_pro, ble_gatt_server, base_component, logger, format, nvs, timer, task, cli) | `components/<name>/` | MIT – © 2022 esp-cpp | https://github.com/esp-cpp/espp |
| esp-nimble-cpp | `components/esp-nimble-cpp/` | Apache-2.0 | https://github.com/h2zero/esp-nimble-cpp |
| {fmt} | `components/format/detail/fmt/` | MIT – © Victor Zverovich and contributors | https://github.com/fmtlib/fmt |
| cli | `components/cli/detail/cli/` | Boost Software License 1.0 | https://github.com/daniele77/cli |
| esp-mqtt | `components/mqtt/` | Apache-2.0 – © Espressif Systems | https://github.com/espressif/esp-mqtt |
| ESP-IDF (beim Bauen verwendet, nicht enthalten) | – | Apache-2.0 – © Espressif Systems | https://github.com/espressif/esp-idf |
| RM67162-Init-Sequenz und Pinbelegung (aus dem LilyGO-Treiber übernommen) | `main/display.cpp` | MIT – © 2023 Xinyuan-LilyGO | https://github.com/Xinyuan-LilyGO/T-Display-S3-AMOLED |
| Schrift Inter (als Bitmap in `main/fonts.h`) | `main/fonts.h` | SIL Open Font License 1.1 – © The Inter Project Authors | https://github.com/rsms/inter |

Die vollständigen Lizenztexte liegen in den jeweiligen Ordnern (`LICENSE`).

Änderung gegenüber espp: In `components/logger/include/logger.hpp` werden Log-Ausgaben über
`esp_log_write` statt `fmt::print` ausgegeben (Funktion `espp_log_out`), damit sie im
Protokoll der Weboberfläche erscheinen.
