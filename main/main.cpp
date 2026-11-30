// Switch 2 Wecker: wakes a Nintendo Switch 2 from sleep by emulating a
// Switch 2 Pro Controller over BLE (espp::Switch2Pro), controllable from Home
// Assistant via MQTT. Board: LilyGO T-Display-S3 AMOLED (1.91", RM67162).

#include <chrono>
#include <system_error>
#include <thread>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"

#include "nvs.hpp"
#include "switch2_pro.hpp"

#include "app.h"
#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.h.example"
#endif
#ifndef DEFAULT_LED_ON
#define DEFAULT_LED_ON 1
#endif

using namespace std::chrono_literals;

static const char *TAG = "main";

AppState g_app;
std::atomic<bool> g_req_wake{false};
std::atomic<bool> g_req_pair{false};
std::atomic<int> g_req_brightness{-1};
std::atomic<int> g_req_led{-1};

static constexpr gpio_num_t BTN_BOOT = GPIO_NUM_0;
static constexpr gpio_num_t BTN_2 = GPIO_NUM_21; // only on the non-touch board

// timings
static constexpr int64_t WAKE_TIMEOUT_US = 30 * 1000000LL;
static constexpr int64_t WAKE_REPEAT_US = 5 * 1000000LL;
static constexpr int64_t HOLD_CONNECTED_US = 3 * 1000000LL; // stay connected this long
static constexpr int64_t HOLD_AFTER_PAIR_US = 6 * 1000000LL;
static constexpr int64_t PAIR_TIMEOUT_US = 120 * 1000000LL;
static constexpr int64_t RESULT_SHOW_US = 8 * 1000000LL;

static void set_state(SwState s) {
  bool changed;
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    changed = g_app.sw != s;
    g_app.sw = s;
  }
  if (changed) {
    ESP_LOGI(TAG, "state -> %s", sw_state_key(s));
    ui_mark_dirty();
    net_publish_state();
  }
}

static uint8_t load_brightness() {
  nvs_handle_t h;
  uint8_t b = 160;
  if (nvs_open("cfg", NVS_READONLY, &h) == ESP_OK) {
    nvs_get_u8(h, "bright", &b);
    nvs_close(h);
  }
  return b;
}

static bool load_led() {
  nvs_handle_t h;
  uint8_t v = DEFAULT_LED_ON;
  if (nvs_open("cfg", NVS_READONLY, &h) == ESP_OK) {
    nvs_get_u8(h, "led", &v);
    nvs_close(h);
  }
  return v != 0;
}

static void save_led(bool on) {
  nvs_handle_t h;
  if (nvs_open("cfg", NVS_READWRITE, &h) == ESP_OK) {
    nvs_set_u8(h, "led", on ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
  }
}

static void save_brightness(uint8_t b) {
  nvs_handle_t h;
  if (nvs_open("cfg", NVS_READWRITE, &h) == ESP_OK) {
    nvs_set_u8(h, "bright", b);
    nvs_commit(h);
    nvs_close(h);
  }
}

// Simple debounced button with short / long press detection.
struct Button {
  gpio_num_t pin;
  bool down = false;
  int64_t since = 0;
  bool long_fired = false;
  enum Event { None, Short, Long };
  Event poll(int64_t now, int64_t long_us) {
    bool pressed = gpio_get_level(pin) == 0;
    Event ev = None;
    if (pressed && !down) {
      down = true;
      since = now;
      long_fired = false;
    } else if (pressed && down) {
      if (!long_fired && now - since > long_us) {
        long_fired = true;
        ev = Long;
      }
    } else if (!pressed && down) {
      down = false;
      if (!long_fired && now - since > 30000)
        ev = Short;
    }
    return ev;
  }
};

extern "C" void app_main(void) {
  esp_log_level_set("*", ESP_LOG_WARN);
  esp_log_level_set(TAG, ESP_LOG_INFO);
  esp_log_level_set("net", ESP_LOG_INFO);
  esp_log_level_set("espp", ESP_LOG_INFO);

  espp::Nvs nvs;
  std::error_code ec;
  nvs.init(ec);
  if (ec)
    ESP_LOGE(TAG, "NVS init failed: %s", ec.message().c_str());

  g_app.brightness = load_brightness();
  g_app.led_on = load_led();
  improv_start();

  // Remember why we (re)started; abnormal resets are shown on the display.
  {
    const esp_reset_reason_t rr = esp_reset_reason();
    const char *txt = "Stromversorgung eingeschaltet";
    bool bad = false;
    switch (rr) {
    case ESP_RST_POWERON:
      break;
    case ESP_RST_SW:
      txt = "Neustart durch Firmware";
      break;
    case ESP_RST_EXT:
      txt = "Reset-Taste";
      break;
    case ESP_RST_USB:
      txt = "Reset über USB";
      break;
    case ESP_RST_BROWNOUT:
      txt = "Unterspannung – Netzteil oder Kabel zu schwach";
      bad = true;
      break;
    case ESP_RST_PANIC:
      txt = "Absturz (Software-Fehler)";
      bad = true;
      break;
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
      txt = "Watchdog (Software hing)";
      bad = true;
      break;
    default:
      txt = "unbekannter Grund";
      bad = true;
    }
    std::lock_guard<std::mutex> lk(g_app.m);
    g_app.reset_text = txt;
    g_app.reset_abnormal = bad;
    if (bad) {
      g_app.notice_until_us = esp_timer_get_time() + 30 * 1000000LL;
      g_app.notice_title = "Board wurde neu gestartet";
      g_app.notice_text = txt;
      g_app.notice_hint = "Hinweis verschwindet nach 30 s";
    }
  }

  if (display_init())
    ui_task_start();

  // --- buttons
  gpio_config_t bc = {};
  bc.pin_bit_mask = (1ULL << BTN_BOOT) | (1ULL << BTN_2);
  bc.mode = GPIO_MODE_INPUT;
  bc.pull_up_en = GPIO_PULLUP_ENABLE;
  gpio_config(&bc);
  Button boot{BTN_BOOT};
  Button b2{BTN_2};

  // --- the emulated controller
  std::atomic<bool> paired_event{false};
  espp::Switch2Pro::Config cfg;
  cfg.device_name = "Pro Controller";
  cfg.wake_console_on_boot_enabled = false; // only wake on request
  cfg.continuous_streaming_enabled = false; // we only connect briefly
  cfg.callbacks.on_paired = [&]() {
    paired_event = true;
    ESP_LOGI(TAG, "Kopplung abgeschlossen");
  };
  cfg.callbacks.on_connected = []() { ESP_LOGI(TAG, "BLE: Switch hat sich verbunden"); };
  cfg.callbacks.on_disconnected = [](espp::BleGattServer::DisconnectReason r) {
    ESP_LOGI(TAG, "BLE: getrennt (Grund %d)", (int)r);
  };
  cfg.callbacks.on_input_streaming = [](bool on) {
    ESP_LOGI(TAG, "BLE: Eingabe-Stream %s", on ? "läuft" : "aus");
  };
  cfg.log_level = espp::Logger::Verbosity::INFO; // visible in web.esphome.io → Logs
  espp::Switch2Pro pad(cfg);
  if (!pad.init()) {
    ESP_LOGE(TAG, "Switch2Pro init failed");
  }
  // WLAN only after Bluetooth is up, so both radios don't start at the same moment.
  std::this_thread::sleep_for(800ms);
  net_start();

  // Go dark right away: with a bond we must not advertise "reconnect", or an
  // awake console would grab us as a controller (and take player 1).
  bool bonded = pad.bonded_console_address().has_value();
  int64_t state_since = esp_timer_get_time();
  int64_t last_wake_adv = 0;
  int64_t connected_at = 0;
  pad.stop_advertising();
  set_state(bonded ? SwState::Ready : SwState::NotPaired);

  auto go_dark = [&]() {
    if (pad.is_connected())
      pad.disconnect();
    pad.stop_advertising();
  };
  auto enter = [&](SwState s) {
    set_state(s);
    state_since = esp_timer_get_time();
  };

  espp::switch2::Pro2InputReport report;
  report.set_power(9, false, false);
  report.set_left_stick(0.f, 0.f);
  report.set_right_stick(0.f, 0.f);
  bool prev_streaming = false;
  int64_t lr_until = 0;
  bool after_pair = false; // the current connection comes from a fresh pairing
  bool radio_paused = false;

  while (true) {
    const int64_t now = esp_timer_get_time();
    SwState st;
    {
      std::lock_guard<std::mutex> lk(g_app.m);
      st = g_app.sw;
    }

    // ---- buttons
    switch (boot.poll(now, 3000000)) {
    case Button::Short:
      g_req_wake = true;
      break;
    case Button::Long:
      g_req_pair = true;
      break;
    default:
      break;
    }
    switch (b2.poll(now, 2000000)) {
    case Button::Short: // second button: pairing mode
      g_req_pair = true;
      break;
    case Button::Long: // info overlay
      {
        std::lock_guard<std::mutex> lk(g_app.m);
        g_app.info_until_us = now + 10000000;
      }
      ui_mark_dirty();
      break;
    default:
      break;
    }

    // ---- brightness
    int nb = g_req_brightness.exchange(-1);
    if (nb >= 0) {
      {
        std::lock_guard<std::mutex> lk(g_app.m);
        g_app.brightness = (uint8_t)nb;
      }
      display_set_brightness((uint8_t)nb);
      save_brightness((uint8_t)nb);
      net_publish_state();
    }

    // ---- LED
    int nl = g_req_led.exchange(-1);
    if (nl >= 0) {
      {
        std::lock_guard<std::mutex> lk(g_app.m);
        g_app.led_on = nl != 0;
      }
      display_set_led(nl != 0);
      save_led(nl != 0);
      net_publish_state();
    }

    // ---- requests
    if (g_req_pair.exchange(false)) {
      go_dark();
      pad.start_pairing();
      enter(SwState::Pairing);
      st = SwState::Pairing;
    }
    if (g_req_wake.exchange(false)) {
      bonded = pad.bonded_console_address().has_value();
      if (!bonded) {
        ESP_LOGW(TAG, "wake requested but not paired");
        {
          std::lock_guard<std::mutex> lk(g_app.m);
          g_app.notice_until_us = now + 10 * 1000000LL;
          g_app.notice_title = "Noch nicht gekoppelt";
          g_app.notice_text = "Zweite Taste drücken, dann auf der Switch:";
          g_app.notice_hint = "Controller › Griff/Reihenfolge ändern";
        }
        ui_mark_dirty();
      } else if (st != SwState::Pairing && st != SwState::Waking && st != SwState::Connected) {
        if (pad.wake_console()) {
          last_wake_adv = now;
          enter(SwState::Waking);
          st = SwState::Waking;
        }
      }
    }

    // ---- state machine
    const bool streaming = pad.is_input_streaming();
    switch (st) {
    case SwState::Pairing:
      if (paired_event.exchange(false)) {
        connected_at = now;
        after_pair = true;
        enter(SwState::Connected);
      } else if (now - state_since > PAIR_TIMEOUT_US) {
        // nobody paired: go back to the previous console (if any) and go dark
        pad.cancel_pairing();
        go_dark();
        bonded = pad.bonded_console_address().has_value();
        enter(bonded ? SwState::Ready : SwState::NotPaired);
      }
      break;
    case SwState::Waking:
      if (pad.is_connected()) {
        connected_at = now;
        after_pair = false;
        enter(SwState::Connected);
      } else if (now - state_since > WAKE_TIMEOUT_US) {
        go_dark();
        enter(SwState::Failed);
      } else if (now - last_wake_adv > WAKE_REPEAT_US) {
        pad.wake_console();
        last_wake_adv = now;
      }
      break;
    case SwState::Connected:
      // Stay connected for a moment so the console is fully up, then let go
      // so the real controllers get player 1.
      if (!pad.is_connected() ||
          now - connected_at > (after_pair ? HOLD_AFTER_PAIR_US : HOLD_CONNECTED_US)) {
        go_dark();
        bonded = pad.bonded_console_address().has_value();
        enter(SwState::Woken);
      }
      break;
    case SwState::Woken:
    case SwState::Failed:
      if (now - state_since > RESULT_SHOW_US)
        enter(bonded ? SwState::Ready : SwState::NotPaired);
      break;
    case SwState::Ready:
    case SwState::NotPaired:
      // Safety net: never stay connected/advertising while idle.
      if (pad.is_connected() || pad.is_advertising())
        go_dark();
      break;
    }

    // ---- give Bluetooth the radio while pairing / waking
    {
      SwState cur;
      {
        std::lock_guard<std::mutex> lk(g_app.m);
        cur = g_app.sw;
      }
      const bool ble_busy =
          cur == SwState::Pairing || cur == SwState::Waking || cur == SwState::Connected;
      // short grace period so the MQTT state update leaves before WLAN stops
      if (ble_busy && !radio_paused && now - state_since > 400000) {
        net_radio_pause();
        radio_paused = true;
        if (cur == SwState::Waking && !pad.is_connected()) {
          pad.wake_console(); // send again now that Bluetooth has the radio
          last_wake_adv = now;
        }
      } else if (!ble_busy && radio_paused) {
        net_radio_resume();
        radio_paused = false;
      }
      const bool link = pad.is_connected();
      bool changed;
      {
        std::lock_guard<std::mutex> lk(g_app.m);
        changed = g_app.console_link != link;
        g_app.console_link = link;
      }
      if (changed) {
        ESP_LOGI(TAG, "Switch %s", link ? "verbunden" : "getrennt");
        ui_mark_dirty();
      }
    }

    // While pairing the console shows "press L + R": do that for ~1 s once input flows.
    if (streaming && !prev_streaming && (st == SwState::Pairing || after_pair))
      lr_until = now + 1000000;
    prev_streaming = streaming;
    const bool lr = now < lr_until;
    report.set_l(lr);
    report.set_r(lr);
    pad.set_input_report(report);

    std::this_thread::sleep_for(20ms);
  }
}
