// Shared state between the Switch logic, the network stack and the display.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#define APP_NAME "Switch2Wake"
#define APP_VERSION "1.4.0"
#define MQTT_BASE "switch2wake"

enum class SwState : uint8_t {
  NotPaired, // no bond stored, controller is dark
  Pairing,   // advertising for a fresh pairing
  Ready,     // bonded, dark, waiting for a wake request
  Waking,    // broadcasting the wake advertisement
  Connected, // console woke up and connected, about to let go
  Woken,     // done, console is on (shown for a few seconds)
  Failed,    // wake timed out
};

struct Tile {
  std::string title;
  std::string value;
  uint16_t color = 0xFFFF; // RGB565 colour of the value text
  bool used = false;
};

struct AppState {
  std::mutex m;
  SwState sw = SwState::NotPaired;
  bool wifi_configured = false;
  bool wifi_up = false;
  bool ap_active = false;     // setup access point is running
  std::string wifi_ssid;      // configured network
  std::string wifi_reason;    // last connection error (German, for the display)
  bool mqtt_configured = false;
  bool mqtt_up = false;
  std::string ip;
  std::string mac;
  Tile tiles[4];
  uint8_t brightness = 160;
  bool led_on = true; // GPIO38: green LED (non-touch board) / display power (touch board)
  int64_t info_until_us = 0; // show info overlay until this time
  std::string reset_text;     // why the board restarted last time (German)
  bool reset_abnormal = false;
  int64_t notice_until_us = 0; // show a notice overlay until this time
  std::string notice_title, notice_text, notice_hint;
  bool console_link = false; // the Switch is connected over BLE (pairing progress)
  bool radio_paused = false; // WLAN paused so Bluetooth has the radio to itself
};

extern AppState g_app;

// Mark the screen for redraw (thread-safe, cheap).
void ui_mark_dirty();

// Requests from MQTT / HTTP / buttons, handled by the main loop.
extern std::atomic<bool> g_req_wake;
extern std::atomic<bool> g_req_pair;
extern std::atomic<int> g_req_brightness; // -1 = none
extern std::atomic<int> g_req_led;        // -1 = none, 0 = off, 1 = on

// display.cpp
bool display_init();
void display_set_brightness(uint8_t level);
void display_set_led(bool on); // GPIO38
void ui_task_start();

// net.cpp
void improv_start(); // call as early as possible (web.esphome.io detection)
void net_start();
void net_publish_state(); // publish switch state + brightness via MQTT (if connected)
void net_radio_pause();   // stop WLAN while pairing/waking (shared antenna)
void net_radio_resume();
const char *sw_state_key(SwState s);
const char *sw_state_text(SwState s);
uint16_t parse_color(const std::string &hex, uint16_t fallback);
