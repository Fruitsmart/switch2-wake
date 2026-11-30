// WLAN (with Improv-Serial provisioning), a tiny config web page, SNTP and
// MQTT with Home Assistant auto-discovery.

#include <cstdlib>
#include <cstring>
#include <atomic>
#include <string>
#include <vector>

#include "driver/usb_serial_jtag.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "mqtt_client.h"
#include "nvs.h"

#include "app.h"
#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.h.example"
#endif

static const char *TAG = "net";

static EventGroupHandle_t s_wifi_ev;
static constexpr int BIT_GOT_IP = BIT0;
static constexpr int BIT_FAIL = BIT1;
static constexpr int BIT_READY = BIT2; // WLAN driver initialised
static esp_mqtt_client_handle_t s_mqtt = nullptr;
static std::string s_node_id;

// ------------------------------------------------------------- helpers
const char *sw_state_key(SwState s) {
  switch (s) {
  case SwState::NotPaired:
    return "nicht_gekoppelt";
  case SwState::Pairing:
    return "koppeln";
  case SwState::Ready:
    return "bereit";
  case SwState::Waking:
    return "weckt";
  case SwState::Connected:
    return "verbunden";
  case SwState::Woken:
    return "geweckt";
  case SwState::Failed:
    return "fehlgeschlagen";
  }
  return "unbekannt";
}

const char *sw_state_text(SwState s) {
  switch (s) {
  case SwState::NotPaired:
    return "nicht gekoppelt";
  case SwState::Pairing:
    return "koppeln…";
  case SwState::Ready:
    return "bereit";
  case SwState::Waking:
    return "wecken…";
  case SwState::Connected:
    return "verbunden";
  case SwState::Woken:
    return "an";
  case SwState::Failed:
    return "keine Antwort";
  }
  return "";
}

uint16_t parse_color(const std::string &hex, uint16_t fallback) {
  std::string h = hex;
  if (!h.empty() && h[0] == '#')
    h = h.substr(1);
  if (h.size() != 6)
    return fallback;
  char *end = nullptr;
  unsigned long v = strtoul(h.c_str(), &end, 16);
  if (!end || *end)
    return fallback;
  uint8_t r = (v >> 16) & 0xFF, gg = (v >> 8) & 0xFF, b = v & 0xFF;
  return (uint16_t)(((r & 0xF8) << 8) | ((gg & 0xFC) << 3) | (b >> 3));
}

static void append_utf8(std::string &out, uint32_t cp) {
  if (cp < 0x80) {
    out += (char)cp;
  } else if (cp < 0x800) {
    out += (char)(0xC0 | (cp >> 6));
    out += (char)(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += (char)(0xE0 | (cp >> 12));
    out += (char)(0x80 | ((cp >> 6) & 0x3F));
    out += (char)(0x80 | (cp & 0x3F));
  } else {
    out += (char)(0xF0 | (cp >> 18));
    out += (char)(0x80 | ((cp >> 12) & 0x3F));
    out += (char)(0x80 | ((cp >> 6) & 0x3F));
    out += (char)(0x80 | (cp & 0x3F));
  }
}

// Minimal JSON lookup for a flat object: returns the string (or raw number /
// literal) value of `key`, decoding escapes. Good enough for {"title":..}.
static bool json_get(const std::string &js, const char *key, std::string &out) {
  std::string pat = std::string("\"") + key + "\"";
  size_t p = 0;
  while ((p = js.find(pat, p)) != std::string::npos) {
    size_t q = p + pat.size();
    while (q < js.size() && isspace((unsigned char)js[q]))
      q++;
    if (q >= js.size() || js[q] != ':') {
      p = q;
      continue;
    }
    q++;
    while (q < js.size() && isspace((unsigned char)js[q]))
      q++;
    if (q >= js.size())
      return false;
    out.clear();
    if (js[q] == '"') {
      q++;
      while (q < js.size() && js[q] != '"') {
        char c = js[q++];
        if (c == '\\' && q < js.size()) {
          char e = js[q++];
          switch (e) {
          case 'n':
            out += ' ';
            break;
          case 't':
            out += ' ';
            break;
          case 'u':
            if (q + 4 <= js.size()) {
              uint32_t cp = strtoul(js.substr(q, 4).c_str(), nullptr, 16);
              q += 4;
              // surrogate pair
              if (cp >= 0xD800 && cp <= 0xDBFF && q + 6 <= js.size() && js[q] == '\\' &&
                  js[q + 1] == 'u') {
                uint32_t lo = strtoul(js.substr(q + 2, 4).c_str(), nullptr, 16);
                q += 6;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
              }
              append_utf8(out, cp);
            }
            break;
          default:
            out += e; // \" \\ \/
          }
        } else {
          out += c;
        }
      }
      return true;
    }
    // number / true / false / null
    while (q < js.size() && js[q] != ',' && js[q] != '}' && !isspace((unsigned char)js[q]))
      out += js[q++];
    if (out == "null")
      out.clear();
    return true;
  }
  return false;
}

static std::string nvs_get_str_or(nvs_handle_t h, const char *key, const char *def) {
  size_t len = 0;
  if (nvs_get_str(h, key, nullptr, &len) != ESP_OK || len == 0)
    return def;
  std::string s(len, '\0');
  nvs_get_str(h, key, s.data(), &len);
  s.resize(strlen(s.c_str()));
  return s;
}

struct MqttCfg {
  std::string host, user, pass;
  int port = 1883;
};

static MqttCfg load_mqtt_cfg() {
  MqttCfg c;
  c.host = DEFAULT_MQTT_HOST;
  c.port = DEFAULT_MQTT_PORT;
  nvs_handle_t h;
  if (nvs_open("cfg", NVS_READONLY, &h) == ESP_OK) {
    c.host = nvs_get_str_or(h, "mqtt_host", DEFAULT_MQTT_HOST);
    c.user = nvs_get_str_or(h, "mqtt_user", "");
    c.pass = nvs_get_str_or(h, "mqtt_pass", "");
    int32_t port = DEFAULT_MQTT_PORT;
    nvs_get_i32(h, "mqtt_port", &port);
    c.port = port;
    nvs_close(h);
  }
  return c;
}

// ------------------------------------------------------------- WLAN
// Credentials live in our own NVS namespace and are only saved after a
// successful connection (the WiFi driver itself runs with RAM storage).
static std::string s_ssid, s_pass;
static esp_timer_handle_t s_reconnect_timer = nullptr;
static std::atomic<bool> s_pause_reconnect{false}; // scanning / provisioning
static std::atomic<bool> s_radio_paused{false};   // WLAN off for Bluetooth
static bool s_ap_active = false;
static int64_t s_down_since = 0;
static constexpr const char *AP_SSID = "Switch2Wake-Setup";

static void set_ip(const std::string &ip, bool up) {
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    g_app.ip = ip;
    g_app.wifi_up = up;
    if (up)
      g_app.wifi_reason.clear();
  }
  ui_mark_dirty();
}

static const char *reason_text(uint8_t r) {
  switch (r) {
  case WIFI_REASON_NO_AP_FOUND:
  case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
  case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
  case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
    return "Netz nicht gefunden (nur 2,4 GHz!)";
  case WIFI_REASON_AUTH_FAIL:
  case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
  case WIFI_REASON_HANDSHAKE_TIMEOUT:
  case WIFI_REASON_MIC_FAILURE:
    return "Passwort falsch?";
  case WIFI_REASON_BEACON_TIMEOUT:
    return "Signal zu schwach";
  default:
    return "Verbindung fehlgeschlagen";
  }
}

static void wifi_connect_now() {
  if (!s_ssid.empty() && !s_pause_reconnect)
    esp_wifi_connect();
}

static void apply_sta_config(const std::string &ssid, const std::string &pass) {
  wifi_config_t wc = {};
  strncpy((char *)wc.sta.ssid, ssid.c_str(), sizeof(wc.sta.ssid));
  strncpy((char *)wc.sta.password, pass.c_str(), sizeof(wc.sta.password));
  wc.sta.threshold.authmode = pass.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_PSK;
  wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH; // WPA2/WPA3 mixed (FritzBox) works
  wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
  wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
  esp_wifi_set_config(WIFI_IF_STA, &wc);
}

static void save_wifi_creds(const std::string &ssid, const std::string &pass) {
  nvs_handle_t h;
  if (nvs_open("cfg", NVS_READWRITE, &h) == ESP_OK) {
    nvs_set_str(h, "wifi_ssid", ssid.c_str());
    nvs_set_str(h, "wifi_pass", pass.c_str());
    nvs_commit(h);
    nvs_close(h);
  }
}

static void start_ap() {
  if (s_ap_active)
    return;
  esp_wifi_set_mode(WIFI_MODE_APSTA);
  wifi_config_t ap = {};
  strcpy((char *)ap.ap.ssid, AP_SSID);
  ap.ap.ssid_len = strlen(AP_SSID);
  ap.ap.authmode = WIFI_AUTH_OPEN;
  ap.ap.max_connection = 2;
  ap.ap.channel = 1;
  esp_wifi_set_config(WIFI_IF_AP, &ap);
  s_ap_active = true;
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    g_app.ap_active = true;
  }
  ESP_LOGI(TAG, "setup access point '%s' started", AP_SSID);
  ui_mark_dirty();
}

static void stop_ap() {
  if (!s_ap_active)
    return;
  esp_wifi_set_mode(WIFI_MODE_STA);
  s_ap_active = false;
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    g_app.ap_active = false;
  }
  ui_mark_dirty();
}

static void wifi_event(void *, esp_event_base_t base, int32_t id, void *data) {
  static int retries = 0;
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
    wifi_connect_now();
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    auto *ev = (wifi_event_sta_disconnected_t *)data;
    if (s_radio_paused)
      return;
    ESP_LOGW(TAG, "WLAN getrennt, Grund %d", ev->reason);
    bool was_up;
    {
      std::lock_guard<std::mutex> lk(g_app.m);
      was_up = g_app.wifi_up;
      g_app.wifi_reason = reason_text(ev->reason);
    }
    set_ip("", false);
    if (was_up || s_down_since == 0)
      s_down_since = esp_timer_get_time();
    xEventGroupSetBits(s_wifi_ev, BIT_FAIL);
    if (s_pause_reconnect)
      return;
    retries++;
    // back off; while the setup AP is up, retry rarely so the AP stays usable
    int ms = s_ap_active ? 30000 : (retries < 5 ? 2000 : 10000);
    esp_timer_stop(s_reconnect_timer);
    esp_timer_start_once(s_reconnect_timer, ms * 1000ULL);
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    retries = 0;
    s_down_since = 0;
    auto *ev = (ip_event_got_ip_t *)data;
    char buf[16];
    snprintf(buf, sizeof(buf), IPSTR, IP2STR(&ev->ip_info.ip));
    ESP_LOGI(TAG, "got IP %s", buf);
    set_ip(buf, true);
    xEventGroupSetBits(s_wifi_ev, BIT_GOT_IP);
  }
}

void net_radio_pause() {
  if (s_radio_paused.exchange(true))
    return;
  ESP_LOGI(TAG, "WLAN pausiert (Bluetooth braucht das Funkmodul)");
  s_pause_reconnect = true;
  esp_timer_stop(s_reconnect_timer);
  if (s_mqtt)
    esp_mqtt_client_stop(s_mqtt);
  esp_wifi_stop();
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    g_app.radio_paused = true;
    g_app.mqtt_up = false;
  }
  set_ip("", false);
}

void net_radio_resume() {
  if (!s_radio_paused.exchange(false))
    return;
  ESP_LOGI(TAG, "WLAN wieder an");
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    g_app.radio_paused = false;
    g_app.wifi_reason.clear();
  }
  s_down_since = 0;
  s_pause_reconnect = false;
  esp_wifi_start(); // STA_START -> connect
  esp_wifi_set_max_tx_power(60);
  if (s_mqtt)
    esp_mqtt_client_start(s_mqtt);
  ui_mark_dirty();
}

// Watchdog: open the setup AP when there is no WLAN for a while, close it
// again once the station connection has been stable for a minute.
static void wifi_watch_task(void *) {
  int64_t up_since = 0;
  while (true) {
    vTaskDelay(pdMS_TO_TICKS(2000));
    const int64_t now = esp_timer_get_time();
    bool up;
    {
      std::lock_guard<std::mutex> lk(g_app.m);
      up = g_app.wifi_up;
    }
    if (s_radio_paused) {
      up_since = 0;
      continue;
    }
    if (up) {
      if (!up_since)
        up_since = now;
      if (s_ap_active && now - up_since > 60 * 1000000LL)
        stop_ap();
    } else {
      up_since = 0;
      if (!s_ap_active && (s_ssid.empty() ||
                           (s_down_since && now - s_down_since > 60 * 1000000LL)))
        start_ap();
    }
  }
}

// Scan for networks without fighting the reconnect loop. Returns SSIDs + RSSI.
struct ApInfo {
  std::string ssid;
  int rssi;
  bool secure;
};
static std::mutex s_scan_mutex;
static std::vector<ApInfo> wifi_scan() {
  std::lock_guard<std::mutex> lk(s_scan_mutex);
  std::vector<ApInfo> out;
  bool up;
  {
    std::lock_guard<std::mutex> lk2(g_app.m);
    up = g_app.wifi_up;
  }
  s_pause_reconnect = true;
  esp_timer_stop(s_reconnect_timer);
  if (!up)
    esp_wifi_disconnect(); // a pending connect attempt blocks scanning
  vTaskDelay(pdMS_TO_TICKS(200));
  wifi_scan_config_t sc = {};
  esp_err_t err = ESP_FAIL;
  for (int i = 0; i < 3 && err != ESP_OK; i++) {
    err = esp_wifi_scan_start(&sc, true);
    if (err != ESP_OK)
      vTaskDelay(pdMS_TO_TICKS(500));
  }
  if (err == ESP_OK) {
    uint16_t n = 20;
    wifi_ap_record_t recs[20];
    esp_wifi_scan_get_ap_records(&n, recs);
    for (int i = 0; i < n; i++) {
      std::string s((char *)recs[i].ssid);
      if (s.empty())
        continue;
      bool dup = false;
      for (auto &a : out)
        dup |= a.ssid == s;
      if (!dup)
        out.push_back({s, recs[i].rssi, recs[i].authmode != WIFI_AUTH_OPEN});
    }
  } else {
    ESP_LOGW(TAG, "scan failed: %s", esp_err_to_name(err));
  }
  s_pause_reconnect = false;
  if (!up)
    wifi_connect_now();
  return out;
}

// Try new credentials for up to `timeout_ms`, tolerating the transient
// disconnects a first association often produces. Saves them on success,
// falls back to the old ones on failure.
static bool wifi_try_credentials(const std::string &ssid, const std::string &pass,
                                 int timeout_ms) {
  s_pause_reconnect = true;
  esp_timer_stop(s_reconnect_timer);
  esp_wifi_disconnect();
  vTaskDelay(pdMS_TO_TICKS(500));
  apply_sta_config(ssid, pass);
  const int64_t deadline = esp_timer_get_time() + timeout_ms * 1000LL;
  bool ok = false;
  while (esp_timer_get_time() < deadline) {
    xEventGroupClearBits(s_wifi_ev, BIT_GOT_IP | BIT_FAIL);
    esp_wifi_connect();
    EventBits_t b = xEventGroupWaitBits(s_wifi_ev, BIT_GOT_IP | BIT_FAIL, pdTRUE, pdFALSE,
                                        pdMS_TO_TICKS(12000));
    if (b & BIT_GOT_IP) {
      ok = true;
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
  if (ok) {
    s_ssid = ssid;
    s_pass = pass;
    save_wifi_creds(ssid, pass);
    std::lock_guard<std::mutex> lk(g_app.m);
    g_app.wifi_configured = true;
    g_app.wifi_ssid = ssid;
  } else {
    apply_sta_config(s_ssid, s_pass); // back to the previous network
  }
  s_pause_reconnect = false;
  if (!ok)
    wifi_connect_now();
  ui_mark_dirty();
  return ok;
}

static void wifi_init() {
  esp_netif_init();
  esp_event_loop_create_default();
  esp_netif_create_default_wifi_sta();
  esp_netif_create_default_wifi_ap();
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  esp_wifi_init(&cfg);

  // Load our credentials; migrate from the driver's flash storage (v1.0.0).
  nvs_handle_t h;
  if (nvs_open("cfg", NVS_READONLY, &h) == ESP_OK) {
    s_ssid = nvs_get_str_or(h, "wifi_ssid", "");
    s_pass = nvs_get_str_or(h, "wifi_pass", "");
    nvs_close(h);
  }
  if (s_ssid.empty() && DEFAULT_WIFI_SSID[0]) {
    // built-in default (secrets.h) – used until something else is saved
    s_ssid = DEFAULT_WIFI_SSID;
    s_pass = DEFAULT_WIFI_PASS;
  }
  if (s_ssid.empty()) {
    wifi_config_t old = {};
    if (esp_wifi_get_config(WIFI_IF_STA, &old) == ESP_OK && old.sta.ssid[0]) {
      s_ssid = (char *)old.sta.ssid;
      s_pass = std::string((char *)old.sta.password, strnlen((char *)old.sta.password, 64));
      save_wifi_creds(s_ssid, s_pass);
    }
  }
  esp_wifi_set_storage(WIFI_STORAGE_RAM);

  esp_timer_create_args_t a = {};
  a.callback = [](void *) { wifi_connect_now(); };
  a.name = "wifi_rc";
  esp_timer_create(&a, &s_reconnect_timer);

  esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, nullptr);
  esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, nullptr);
  esp_wifi_set_mode(WIFI_MODE_STA);
  esp_wifi_set_ps(WIFI_PS_MIN_MODEM); // required while BLE is active
  if (!s_ssid.empty())
    apply_sta_config(s_ssid, s_pass);
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    g_app.wifi_configured = !s_ssid.empty();
    g_app.wifi_ssid = s_ssid;
  }
  esp_netif_set_hostname(esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"), "switch2wake");
  esp_wifi_start();
  esp_wifi_set_max_tx_power(60); // 15 dBm: plenty indoors, smaller current peaks
  if (s_ssid.empty())
    start_ap();
  xTaskCreatePinnedToCore(wifi_watch_task, "wifi_watch", 3072, nullptr, 2, nullptr, 0);
  xEventGroupSetBits(s_wifi_ev, BIT_READY);
}

// ------------------------------------------------------------- Improv Serial
// https://www.improv-wifi.com/serial/  — lets web.esphome.io set the WLAN.
enum : uint8_t {
  IMP_STATE = 0x01,
  IMP_ERROR = 0x02,
  IMP_RPC = 0x03,
  IMP_RESULT = 0x04,
};

static void improv_send(uint8_t type, const uint8_t *data, uint8_t len) {
  uint8_t pkt[256 + 12];
  memcpy(pkt, "IMPROV", 6);
  pkt[6] = 1; // version
  pkt[7] = type;
  pkt[8] = len;
  memcpy(pkt + 9, data, len);
  uint8_t sum = 0;
  for (int i = 0; i < 9 + len; i++)
    sum += pkt[i];
  pkt[9 + len] = sum;
  pkt[10 + len] = '\n';
  usb_serial_jtag_write_bytes(pkt, 11 + len, pdMS_TO_TICKS(20));
}

static void improv_state(uint8_t st) { improv_send(IMP_STATE, &st, 1); }
static void improv_error(uint8_t e) { improv_send(IMP_ERROR, &e, 1); }

static void improv_result(uint8_t cmd, std::initializer_list<std::string> strs) {
  uint8_t buf[256];
  size_t n = 2;
  for (const auto &s : strs) {
    if (n + 1 + s.size() > sizeof(buf))
      break;
    buf[n++] = (uint8_t)s.size();
    memcpy(buf + n, s.data(), s.size());
    n += s.size();
  }
  buf[0] = cmd;
  buf[1] = (uint8_t)(n - 2);
  improv_send(IMP_RESULT, buf, (uint8_t)n);
}

static std::string device_url() {
  std::lock_guard<std::mutex> lk(g_app.m);
  return g_app.ip.empty() ? std::string() : "http://" + g_app.ip;
}

static void improv_handle(uint8_t cmd, const uint8_t *d, uint8_t len) {
  if (cmd == 0x01 || cmd == 0x04)
    xEventGroupWaitBits(s_wifi_ev, BIT_READY, pdFALSE, pdTRUE, pdMS_TO_TICKS(10000));
  switch (cmd) {
  case 0x01: { // send Wi-Fi settings
    if (len < 1 || d[0] + 1 > len) {
      improv_error(0x01);
      return;
    }
    uint8_t sl = d[0];
    uint8_t pl = (sl + 1 < len) ? d[sl + 1] : 0;
    if (sl == 0 || sl > 32 || pl > 63 || sl + 2 + pl > len) {
      improv_error(0x01);
      return;
    }
    std::string ssid((const char *)d + 1, sl), pass((const char *)d + sl + 2, pl);
    improv_state(0x03); // provisioning
    if (wifi_try_credentials(ssid, pass, 30000)) {
      improv_state(0x04);
      improv_result(0x01, {device_url()});
      vTaskDelay(pdMS_TO_TICKS(1500));
      esp_restart(); // bring MQTT/SNTP up cleanly on the new network
    } else {
      improv_error(0x03); // unable to connect
      improv_state(0x02);
    }
    break;
  }
  case 0x02: { // current state
    bool up;
    {
      std::lock_guard<std::mutex> lk(g_app.m);
      up = g_app.wifi_up;
    }
    if (up) {
      improv_state(0x04);
      improv_result(0x02, {device_url()});
    } else {
      improv_state(0x02);
    }
    break;
  }
  case 0x03: // device info
    improv_result(0x03, {APP_NAME, APP_VERSION, "ESP32-S3", "Switch 2 Wecker"});
    break;
  case 0x04: { // scan
    for (const auto &ap : wifi_scan())
      improv_result(0x04, {ap.ssid, std::to_string(ap.rssi), ap.secure ? "YES" : "NO"});
    uint8_t end[2] = {0x04, 0x00};
    improv_send(IMP_RESULT, end, 2);
    break;
  }
  default:
    improv_error(0x02); // unknown RPC
  }
}

static void improv_task(void *) {
  uint8_t buf[300];
  size_t n = 0;
  while (true) {
    int r = usb_serial_jtag_read_bytes(buf + n, sizeof(buf) - n, pdMS_TO_TICKS(100));
    if (r <= 0)
      continue;
    n += r;
    // look for packets
    while (n >= 10) {
      if (memcmp(buf, "IMPROV", 6) != 0) {
        // drop up to the next 'I'
        size_t i = 1;
        while (i < n && buf[i] != 'I')
          i++;
        memmove(buf, buf + i, n - i);
        n -= i;
        continue;
      }
      uint8_t type = buf[7], len = buf[8];
      size_t total = 10 + len;
      if (n < total)
        break;
      uint8_t sum = 0;
      for (size_t i = 0; i < 9 + len; i++)
        sum += buf[i];
      if (sum == buf[9 + len] && buf[6] == 1 && type == IMP_RPC && len >= 2) {
        uint8_t cmd = buf[9], dlen = buf[10];
        if (dlen + 2 <= len)
          improv_handle(cmd, buf + 11, dlen);
        else
          improv_error(0x01);
      } else if (sum != buf[9 + len]) {
        improv_error(0x01);
      }
      memmove(buf, buf + total, n - total);
      n -= total;
    }
    if (n == sizeof(buf))
      n = 0;
  }
}

// ------------------------------------------------------------- log ring buffer
static constexpr size_t LOG_RING = 12 * 1024;
static char s_log[LOG_RING];
static size_t s_log_head = 0; // next write position
static bool s_log_wrapped = false;
static portMUX_TYPE s_log_mux = portMUX_INITIALIZER_UNLOCKED;

static void log_ring_append(const char *p, int len) {
  taskENTER_CRITICAL(&s_log_mux);
  for (int i = 0; i < len; i++) {
    char c = p[i];
    if (c == '\033') // drop colour escape sequences
      continue;
    s_log[s_log_head++] = c;
    if (s_log_head == LOG_RING) {
      s_log_head = 0;
      s_log_wrapped = true;
    }
  }
  taskEXIT_CRITICAL(&s_log_mux);
}

static std::string log_ring_dump() {
  std::string out;
  out.reserve(LOG_RING);
  taskENTER_CRITICAL(&s_log_mux);
  if (s_log_wrapped)
    out.append(s_log + s_log_head, LOG_RING - s_log_head);
  out.append(s_log, s_log_head);
  taskEXIT_CRITICAL(&s_log_mux);
  return out;
}

void improv_start() {
  if (!s_wifi_ev)
    s_wifi_ev = xEventGroupCreate();
  usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
  if (usb_serial_jtag_driver_install(&cfg) != ESP_OK)
    return;
  // Mirror log output to USB without ever blocking (dropped when nobody listens)
  // and keep the last lines in RAM for the /log web page.
  static vprintf_like_t uart_vprintf = nullptr;
  uart_vprintf = esp_log_set_vprintf([](const char *fmt, va_list ap) -> int {
    char line[256];
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(line, sizeof(line), fmt, ap2);
    va_end(ap2);
    if (n > 0) {
      int len = n < (int)sizeof(line) ? n : (int)sizeof(line) - 1;
      usb_serial_jtag_write_bytes(line, len, 0);
      log_ring_append(line, len);
    }
    return uart_vprintf ? uart_vprintf(fmt, ap) : n;
  });
  xTaskCreatePinnedToCore(improv_task, "improv", 6144, nullptr, 2, nullptr, 0);
}

// ------------------------------------------------------------- MQTT
static std::string t(const char *suffix) { return std::string(MQTT_BASE "/") + suffix; }

static void mqtt_pub(const std::string &topic, const std::string &payload, bool retain) {
  if (s_mqtt)
    esp_mqtt_client_publish(s_mqtt, topic.c_str(), payload.data(), (int)payload.size(), 1,
                            retain);
}

void net_publish_state() {
  bool up;
  SwState sw;
  int bri;
  bool led;
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    up = g_app.mqtt_up;
    sw = g_app.sw;
    bri = g_app.brightness;
    led = g_app.led_on;
  }
  if (!up)
    return;
  mqtt_pub(t("state"), sw_state_key(sw), true);
  mqtt_pub(t("brightness"), std::to_string(bri), true);
  mqtt_pub(t("led"), led ? "ON" : "OFF", true);
  std::string rst;
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    rst = g_app.reset_text;
  }
  mqtt_pub(t("reset"), rst, true);
}

static void publish_discovery() {
  const std::string dev = "\"dev\":{\"ids\":[\"" + s_node_id +
                          "\"],\"name\":\"Switch 2 Wecker\",\"mf\":\"DIY\",\"mdl\":\"LilyGO "
                          "T-Display-S3 AMOLED\",\"sw\":\"" APP_VERSION "\"}";
  const std::string avail = "\"avty_t\":\"" MQTT_BASE "/status\"";
  auto cfg = [&](const char *comp, const char *obj, const std::string &body) {
    std::string topic = std::string("homeassistant/") + comp + "/" + s_node_id + "/" + obj + "/config";
    std::string js = "{" + body + ",\"uniq_id\":\"" + s_node_id + "_" + obj + "\"," + avail +
                     "," + dev + "}";
    mqtt_pub(topic, js, true);
  };
  cfg("button", "wake",
      "\"name\":\"Aufwecken\",\"cmd_t\":\"" MQTT_BASE "/cmd/wake\",\"pl_prs\":\"PRESS\","
      "\"ic\":\"mdi:nintendo-switch\"");
  cfg("button", "pair",
      "\"name\":\"Controller koppeln\",\"cmd_t\":\"" MQTT_BASE "/cmd/pair\",\"pl_prs\":\"PRESS\","
      "\"ic\":\"mdi:bluetooth-connect\",\"ent_cat\":\"config\"");
  cfg("sensor", "state",
      "\"name\":\"Status\",\"stat_t\":\"" MQTT_BASE "/state\",\"ic\":\"mdi:nintendo-switch\"");
  cfg("switch", "led",
      "\"name\":\"Grüne LED\",\"cmd_t\":\"" MQTT_BASE "/cmd/led\",\"stat_t\":\"" MQTT_BASE
      "/led\",\"ic\":\"mdi:led-on\",\"ent_cat\":\"config\"");
  cfg("sensor", "reset",
      "\"name\":\"Letzter Neustart\",\"stat_t\":\"" MQTT_BASE "/reset\",\"ic\":\"mdi:restart-alert\","
      "\"ent_cat\":\"diagnostic\"");
  cfg("number", "brightness",
      "\"name\":\"Display-Helligkeit\",\"cmd_t\":\"" MQTT_BASE "/cmd/brightness\",\"stat_t\":\"" MQTT_BASE
      "/brightness\",\"min\":0,\"max\":255,\"step\":5,\"ic\":\"mdi:brightness-6\","
      "\"ent_cat\":\"config\"");
}

static void handle_tile(int idx, const std::string &payload) {
  Tile tile;
  if (!payload.empty()) {
    if (payload[0] == '{') {
      std::string color;
      json_get(payload, "title", tile.title);
      json_get(payload, "value", tile.value);
      if (json_get(payload, "color", color))
        tile.color = parse_color(color, 0xFFFF);
    } else {
      tile.value = payload;
    }
    tile.used = !(tile.title.empty() && tile.value.empty());
  }
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    g_app.tiles[idx] = tile;
  }
  ui_mark_dirty();
}

static void mqtt_event(void *, esp_event_base_t, int32_t id, void *data) {
  auto *ev = (esp_mqtt_event_handle_t)data;
  switch ((esp_mqtt_event_id_t)id) {
  case MQTT_EVENT_CONNECTED:
    ESP_LOGI(TAG, "MQTT connected");
    {
      std::lock_guard<std::mutex> lk(g_app.m);
      g_app.mqtt_up = true;
    }
    mqtt_pub(t("status"), "online", true);
    publish_discovery();
    esp_mqtt_client_subscribe(s_mqtt, MQTT_BASE "/cmd/#", 1);
    esp_mqtt_client_subscribe(s_mqtt, MQTT_BASE "/tile/+", 1);
    net_publish_state();
    ui_mark_dirty();
    break;
  case MQTT_EVENT_DISCONNECTED:
    {
      std::lock_guard<std::mutex> lk(g_app.m);
      g_app.mqtt_up = false;
    }
    ui_mark_dirty();
    break;
  case MQTT_EVENT_DATA: {
    if (ev->current_data_offset != 0 || ev->data_len != ev->total_data_len)
      break; // ignore fragmented (oversized) messages
    std::string topic(ev->topic, ev->topic_len);
    std::string payload(ev->data, ev->data_len);
    if (topic == MQTT_BASE "/cmd/wake") {
      g_req_wake = true;
    } else if (topic == MQTT_BASE "/cmd/pair") {
      g_req_pair = true;
    } else if (topic == MQTT_BASE "/cmd/led") {
      g_req_led = (payload == "ON" || payload == "1" || payload == "on") ? 1 : 0;
    } else if (topic == MQTT_BASE "/cmd/brightness") {
      int v = atoi(payload.c_str());
      g_req_brightness = v < 0 ? 0 : (v > 255 ? 255 : v);
    } else if (topic.rfind(MQTT_BASE "/tile/", 0) == 0) {
      int idx = atoi(topic.c_str() + strlen(MQTT_BASE "/tile/")) - 1;
      if (idx >= 0 && idx < 4)
        handle_tile(idx, payload);
    }
    break;
  }
  default:
    break;
  }
}

static void mqtt_start() {
  MqttCfg c = load_mqtt_cfg();
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    g_app.mqtt_configured = !c.host.empty();
  }
  if (c.host.empty())
    return;
  static std::string uri, user, pass, lwt_topic;
  uri = "mqtt://" + c.host + ":" + std::to_string(c.port);
  user = c.user;
  pass = c.pass;
  lwt_topic = t("status");
  esp_mqtt_client_config_t cfg = {};
  cfg.broker.address.uri = uri.c_str();
  if (!user.empty()) {
    cfg.credentials.username = user.c_str();
    cfg.credentials.authentication.password = pass.c_str();
  }
  cfg.credentials.client_id = s_node_id.c_str();
  cfg.session.last_will.topic = lwt_topic.c_str();
  cfg.session.last_will.msg = "offline";
  cfg.session.last_will.retain = 1;
  cfg.session.last_will.qos = 1;
  cfg.session.keepalive = 30;
  cfg.network.reconnect_timeout_ms = 5000;
  s_mqtt = esp_mqtt_client_init(&cfg);
  esp_mqtt_client_register_event(s_mqtt, MQTT_EVENT_ANY, mqtt_event, nullptr);
  esp_mqtt_client_start(s_mqtt);
}

// ------------------------------------------------------------- web page
static std::string html_escape(const std::string &s) {
  std::string o;
  for (char c : s) {
    switch (c) {
    case '<':
      o += "&lt;";
      break;
    case '>':
      o += "&gt;";
      break;
    case '&':
      o += "&amp;";
      break;
    case '"':
      o += "&quot;";
      break;
    default:
      o += c;
    }
  }
  return o;
}

static std::string url_decode(const char *s) {
  std::string o;
  for (; *s; s++) {
    if (*s == '+') {
      o += ' ';
    } else if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
      char hex[3] = {s[1], s[2], 0};
      o += (char)strtol(hex, nullptr, 16);
      s += 2;
    } else {
      o += *s;
    }
  }
  return o;
}

static const char *PAGE_HEAD =
    "<!doctype html><html lang=de><head><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Switch 2 Wecker</title><style>"
    "body{font-family:system-ui,sans-serif;background:#111;color:#eee;max-width:480px;margin:auto;padding:20px}"
    "h1{font-size:22px}label{display:block;margin:12px 0 4px;color:#aaa}"
    "input{width:100%;padding:10px;border-radius:8px;border:1px solid #333;background:#1b1b22;color:#eee;box-sizing:border-box}"
    "button{margin-top:16px;padding:12px 18px;border:0;border-radius:8px;background:#e60012;color:#fff;font-size:16px}"
    ".row{display:flex;gap:10px}.row form{flex:1}.row button{width:100%;background:#2d2f3a}"
    ".card{background:#1b1b22;border-radius:12px;padding:14px;margin:14px 0}"
    "</style></head><body><h1>Switch 2 Wecker</h1>";

static esp_err_t page_root(httpd_req_t *req) {
  MqttCfg c = load_mqtt_cfg();
  SwState sw;
  bool mq;
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    sw = g_app.sw;
    mq = g_app.mqtt_up;
  }
  std::string ssid, reason;
  bool wifi_up, ap;
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    ssid = g_app.wifi_ssid;
    reason = g_app.wifi_reason;
    wifi_up = g_app.wifi_up;
    ap = g_app.ap_active;
  }
  std::string opts;
  if (ap || !wifi_up)
    for (const auto &a : wifi_scan())
      opts += "<option value=\"" + html_escape(a.ssid) + "\">" + std::to_string(a.rssi) + " dBm</option>";
  std::string h = PAGE_HEAD;
  h += "<div class=card>WLAN: <b>";
  h += wifi_up ? html_escape(ssid) + " (verbunden)"
               : (ssid.empty() ? std::string("nicht eingerichtet")
                               : html_escape(ssid) + " – " + html_escape(reason.empty() ? "getrennt" : reason));
  std::string rst;
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    rst = g_app.reset_text;
  }
  h += "</b><br>Letzter Neustart: <b>" + html_escape(rst);
  h += "</b><br>Switch: <b>";
  h += sw_state_text(sw);
  h += "</b><br>MQTT: <b>";
  h += mq ? "verbunden" : (c.host.empty() ? "nicht eingerichtet" : "getrennt");
  h += "</b></div><div class=row>"
       "<form method=post action=/wake><button>Switch aufwecken</button></form>"
       "<form method=post action=/pair><button>Neu koppeln</button></form></div>"
       "<div class=row><form method=post action=/led><button>Grüne LED an/aus</button></form></div>"
       "<form method=post action=/save>"
       "<div class=card><b>WLAN</b> <span style='color:#888'>(nur 2,4 GHz)</span>"
       "<label>Netzwerk</label><input name=ssid list=nets autocomplete=off value=\"" +
       html_escape(ssid) + "\"><datalist id=nets>" + opts +
       "</datalist><label>WLAN-Passwort</label><input name=wpass type=password placeholder=\"" +
       (ssid.empty() ? "" : "(unverändert)") + "\"></div>"
       "<div class=card><b>MQTT-Broker</b>"
       "<label>Host / IP</label><input name=host value=\"" +
       html_escape(c.host) +
       "\"><label>Port</label><input name=port type=number value=\"" + std::to_string(c.port) +
       "\"><label>Benutzer</label><input name=user autocomplete=off value=\"" + html_escape(c.user) +
       "\"><label>Passwort</label><input name=pass type=password placeholder=\"" +
       (c.pass.empty() ? "" : "(unverändert)") +
       "\"><button>Speichern &amp; neu starten</button></div></form>"
       "<p style='color:#777;font-size:13px'>" APP_NAME " " APP_VERSION
       " · <a href=/log style='color:#9cf'>Protokoll</a></p></body></html>";
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  return httpd_resp_send(req, h.c_str(), h.size());
}

static esp_err_t send_msg(httpd_req_t *req, const char *msg) {
  std::string h = PAGE_HEAD;
  h += "<div class=card>";
  h += msg;
  h += "</div><a href=/ style='color:#9cf'>Zurück</a></body></html>";
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  return httpd_resp_send(req, h.c_str(), h.size());
}

static void restart_task(void *) {
  vTaskDelay(pdMS_TO_TICKS(1000));
  esp_restart();
}

static esp_err_t page_save(httpd_req_t *req) {
  char body[1024] = {};
  int len = req->content_len < sizeof(body) - 1 ? req->content_len : sizeof(body) - 1;
  int got = 0;
  while (got < len) {
    int r = httpd_req_recv(req, body + got, len - got);
    if (r <= 0)
      return ESP_FAIL;
    got += r;
  }
  char v[200];
  MqttCfg old = load_mqtt_cfg();
  nvs_handle_t h;
  if (nvs_open("cfg", NVS_READWRITE, &h) != ESP_OK)
    return send_msg(req, "Fehler beim Speichern.");
  if (httpd_query_key_value(body, "ssid", v, sizeof(v)) == ESP_OK) {
    std::string ssid = url_decode(v);
    char pw[200] = "";
    bool pw_given = httpd_query_key_value(body, "wpass", pw, sizeof(pw)) == ESP_OK && pw[0];
    if (!ssid.empty() && (ssid != s_ssid || pw_given)) {
      nvs_set_str(h, "wifi_ssid", ssid.c_str());
      nvs_set_str(h, "wifi_pass", pw_given ? url_decode(pw).c_str() : "");
    }
  }
  if (httpd_query_key_value(body, "host", v, sizeof(v)) == ESP_OK)
    nvs_set_str(h, "mqtt_host", url_decode(v).c_str());
  if (httpd_query_key_value(body, "port", v, sizeof(v)) == ESP_OK) {
    int p = atoi(url_decode(v).c_str());
    nvs_set_i32(h, "mqtt_port", p > 0 ? p : 1883);
  }
  if (httpd_query_key_value(body, "user", v, sizeof(v)) == ESP_OK)
    nvs_set_str(h, "mqtt_user", url_decode(v).c_str());
  if (httpd_query_key_value(body, "pass", v, sizeof(v)) == ESP_OK && v[0])
    nvs_set_str(h, "mqtt_pass", url_decode(v).c_str());
  else if (old.pass.empty())
    nvs_set_str(h, "mqtt_pass", "");
  nvs_commit(h);
  nvs_close(h);
  xTaskCreate(restart_task, "rst", 2048, nullptr, 1, nullptr);
  return send_msg(req, "Gespeichert. Das Board startet neu. Das Display zeigt danach die neue "
                       "IP-Adresse – oder den Fehler, falls das WLAN nicht klappt.");
}

static esp_err_t page_wake(httpd_req_t *req) {
  g_req_wake = true;
  return send_msg(req, "Switch wird geweckt…");
}

static esp_err_t page_led(httpd_req_t *req) {
  bool on;
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    on = g_app.led_on;
  }
  g_req_led = on ? 0 : 1;
  return send_msg(req, on ? "LED aus." : "LED an.");
}

static esp_err_t page_pair(httpd_req_t *req) {
  g_req_pair = true;
  return send_msg(req, "Kopplungsmodus aktiv. Auf der Switch 2: Controller &gt; "
                       "Griff/Reihenfolge ändern.");
}

static esp_err_t page_log(httpd_req_t *req) {
  std::string log = log_ring_dump();
  httpd_resp_set_type(req, "text/plain; charset=utf-8");
  return httpd_resp_send(req, log.data(), log.size());
}

static void http_start() {
  httpd_handle_t srv = nullptr;
  httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
  cfg.stack_size = 8192;
  if (httpd_start(&srv, &cfg) != ESP_OK)
    return;
  httpd_uri_t u1 = {.uri = "/", .method = HTTP_GET, .handler = page_root, .user_ctx = nullptr};
  httpd_uri_t u2 = {.uri = "/save", .method = HTTP_POST, .handler = page_save, .user_ctx = nullptr};
  httpd_uri_t u3 = {.uri = "/wake", .method = HTTP_POST, .handler = page_wake, .user_ctx = nullptr};
  httpd_uri_t u4 = {.uri = "/pair", .method = HTTP_POST, .handler = page_pair, .user_ctx = nullptr};
  httpd_register_uri_handler(srv, &u1);
  httpd_register_uri_handler(srv, &u2);
  httpd_register_uri_handler(srv, &u3);
  httpd_register_uri_handler(srv, &u4);
  httpd_uri_t u6 = {.uri = "/led", .method = HTTP_POST, .handler = page_led, .user_ctx = nullptr};
  httpd_register_uri_handler(srv, &u6);
  httpd_uri_t u5 = {.uri = "/log", .method = HTTP_GET, .handler = page_log, .user_ctx = nullptr};
  httpd_register_uri_handler(srv, &u5);
}

// ------------------------------------------------------------- start
void net_start() {
  if (!s_wifi_ev)
    s_wifi_ev = xEventGroupCreate();
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  char buf[32];
  snprintf(buf, sizeof(buf), "switch2wake_%02x%02x%02x", mac[3], mac[4], mac[5]);
  s_node_id = buf;
  snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3],
           mac[4], mac[5]);
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    g_app.mac = buf;
  }

  wifi_init();

  setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
  tzset();
  esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
  esp_netif_sntp_init(&sntp);

  http_start();
  mqtt_start();
}
