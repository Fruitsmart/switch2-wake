// RM67162 AMOLED (LilyGO T-Display-S3 AMOLED 1.91") QSPI driver + a small
// strip renderer and the user interface.

#include <atomic>
#include <cstring>
#include <ctime>
#include <string>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app.h"
#include "fonts.h"

static const char *TAG = "display";

// ---- pins (identical on the touch and non-touch 1.91" boards) ----
static constexpr gpio_num_t PIN_CS = GPIO_NUM_6;
static constexpr gpio_num_t PIN_SCK = GPIO_NUM_47;
static constexpr gpio_num_t PIN_D0 = GPIO_NUM_18;
static constexpr gpio_num_t PIN_D1 = GPIO_NUM_7;
static constexpr gpio_num_t PIN_D2 = GPIO_NUM_48;
static constexpr gpio_num_t PIN_D3 = GPIO_NUM_5;
static constexpr gpio_num_t PIN_RST = GPIO_NUM_17;
// GPIO38: display power enable on the touch version, green LED on the non-touch one.
static constexpr gpio_num_t PIN_PWR = GPIO_NUM_38;

static constexpr int W = 536;
static constexpr int H = 240;
static constexpr int STRIP_H = 24; // 536*24*2 = 25.7 KB DMA buffer
static constexpr int MAX_XFER = W * STRIP_H * 2 + 64;

static spi_device_handle_t s_spi = nullptr;
static uint16_t *s_strip = nullptr;
static TaskHandle_t s_ui_task = nullptr;
static std::atomic<bool> s_dirty{true};
static bool s_first_frame_done = false;

// ---------------------------------------------------------------- low level
static void lcd_cmd(uint8_t cmd, const uint8_t *data, size_t len) {
  gpio_set_level(PIN_CS, 0);
  spi_transaction_t t = {};
  t.flags = SPI_TRANS_MULTILINE_CMD | SPI_TRANS_MULTILINE_ADDR;
  t.cmd = 0x02;
  t.addr = (uint32_t)cmd << 8;
  t.tx_buffer = len ? data : nullptr;
  t.length = 8 * len;
  spi_device_polling_transmit(s_spi, &t);
  gpio_set_level(PIN_CS, 1);
}

static void lcd_cmd1(uint8_t cmd, uint8_t v) { lcd_cmd(cmd, &v, 1); }

static void lcd_window(int x0, int y0, int x1, int y1) {
  uint8_t ca[4] = {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1};
  uint8_t ra[4] = {(uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1};
  lcd_cmd(0x2A, ca, 4);
  lcd_cmd(0x2B, ra, 4);
  lcd_cmd(0x2C, nullptr, 0);
}

static void lcd_push(const uint16_t *px, size_t count) {
  gpio_set_level(PIN_CS, 0);
  spi_transaction_ext_t t = {};
  t.base.flags = SPI_TRANS_MODE_QIO;
  t.base.cmd = 0x32;
  t.base.addr = 0x002C00;
  t.base.tx_buffer = px;
  t.base.length = count * 16;
  spi_device_polling_transmit(s_spi, (spi_transaction_t *)&t);
  gpio_set_level(PIN_CS, 1);
}

static std::atomic<int> s_pending_brightness{-1};

// Thread-safe: the actual SPI write happens in the UI task.
void display_set_brightness(uint8_t level) {
  s_pending_brightness = level;
  if (s_ui_task)
    xTaskNotifyGive(s_ui_task);
}

void display_set_led(bool on) { gpio_set_level(PIN_PWR, on ? 1 : 0); }

bool display_init() {
  gpio_config_t io = {};
  io.pin_bit_mask = (1ULL << PIN_CS) | (1ULL << PIN_RST) | (1ULL << PIN_PWR);
  io.mode = GPIO_MODE_OUTPUT;
  gpio_config(&io);
  bool led;
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    led = g_app.led_on;
  }
  gpio_set_level(PIN_PWR, led ? 1 : 0);
  gpio_set_level(PIN_CS, 1);
  gpio_set_level(PIN_RST, 1);
  vTaskDelay(pdMS_TO_TICKS(50));
  gpio_set_level(PIN_RST, 0);
  vTaskDelay(pdMS_TO_TICKS(100));
  gpio_set_level(PIN_RST, 1);
  vTaskDelay(pdMS_TO_TICKS(150));

  spi_bus_config_t bus = {};
  bus.data0_io_num = PIN_D0;
  bus.data1_io_num = PIN_D1;
  bus.sclk_io_num = PIN_SCK;
  bus.data2_io_num = PIN_D2;
  bus.data3_io_num = PIN_D3;
  bus.data4_io_num = -1;
  bus.data5_io_num = -1;
  bus.data6_io_num = -1;
  bus.data7_io_num = -1;
  bus.max_transfer_sz = MAX_XFER;
  bus.flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_GPIO_PINS;
  if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) {
    ESP_LOGE(TAG, "spi_bus_initialize failed");
    return false;
  }
  spi_device_interface_config_t dev = {};
  dev.command_bits = 8;
  dev.address_bits = 24;
  dev.mode = 0;
  dev.clock_speed_hz = 40 * 1000 * 1000; // conservative; panel is fine up to 75 MHz
  dev.spics_io_num = -1;
  dev.flags = SPI_DEVICE_HALFDUPLEX;
  dev.queue_size = 4;
  if (spi_bus_add_device(SPI2_HOST, &dev, &s_spi) != ESP_OK) {
    ESP_LOGE(TAG, "spi_bus_add_device failed");
    return false;
  }

  s_strip = (uint16_t *)heap_caps_malloc(W * STRIP_H * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  if (!s_strip) {
    ESP_LOGE(TAG, "no memory for strip buffer");
    return false;
  }

  // Init sequence from LilyGO (RM67162, QSPI). Sent twice like the vendor driver.
  for (int pass = 0; pass < 2; pass++) {
    lcd_cmd1(0xFE, 0x00);
    lcd_cmd(0x11, nullptr, 0); // sleep out
    vTaskDelay(pdMS_TO_TICKS(120));
    lcd_cmd1(0xFE, 0x05);
    lcd_cmd1(0x05, 0x05);
    lcd_cmd1(0xFE, 0x01);
    lcd_cmd1(0x73, 0x25);
    lcd_cmd1(0xFE, 0x00);
    lcd_cmd1(0x36, 0x60); // MX | MV -> landscape 536 x 240
    lcd_cmd1(0x3A, 0x55); // 16 bit/pixel
    lcd_cmd1(0x51, 0x00); // brightness 0 while we clear the screen
    lcd_cmd(0x29, nullptr, 0); // display on
    vTaskDelay(pdMS_TO_TICKS(120));
  }
  // clear
  memset(s_strip, 0, W * STRIP_H * 2);
  for (int y = 0; y < H; y += STRIP_H) {
    lcd_window(0, y, W - 1, y + STRIP_H - 1);
    lcd_push(s_strip, W * STRIP_H);
  }
  return true;
}

// ---------------------------------------------------------------- renderer
// All drawing goes into the current strip [s_y0, s_y0 + STRIP_H).
static int s_y0 = 0;

static inline uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static inline uint16_t blend(uint16_t fg, uint16_t bg, uint8_t a /*0..15*/) {
  if (a == 0)
    return bg;
  if (a >= 15)
    return fg;
  uint32_t rf = fg >> 11, gf = (fg >> 5) & 0x3F, bf = fg & 0x1F;
  uint32_t rb = bg >> 11, gb = (bg >> 5) & 0x3F, bb = bg & 0x1F;
  uint32_t r = (rf * a + rb * (15 - a)) / 15;
  uint32_t gg = (gf * a + gb * (15 - a)) / 15;
  uint32_t b = (bf * a + bb * (15 - a)) / 15;
  return (uint16_t)((r << 11) | (gg << 5) | b);
}

static inline void px(int x, int y, uint16_t c) {
  if (x < 0 || x >= W)
    return;
  int ly = y - s_y0;
  if (ly < 0 || ly >= STRIP_H)
    return;
  s_strip[ly * W + x] = c;
}

static inline void px_blend(int x, int y, uint16_t c, uint8_t a) {
  if (x < 0 || x >= W)
    return;
  int ly = y - s_y0;
  if (ly < 0 || ly >= STRIP_H)
    return;
  uint16_t &d = s_strip[ly * W + x];
  d = blend(c, d, a);
}

static void fill_rect(int x, int y, int w, int h, uint16_t c) {
  int ya = y > s_y0 ? y : s_y0;
  int yb = (y + h) < (s_y0 + STRIP_H) ? (y + h) : (s_y0 + STRIP_H);
  int xa = x < 0 ? 0 : x;
  int xb = (x + w) > W ? W : (x + w);
  for (int yy = ya; yy < yb; yy++) {
    uint16_t *row = &s_strip[(yy - s_y0) * W];
    for (int xx = xa; xx < xb; xx++)
      row[xx] = c;
  }
}

// Filled circle / rounded rect with simple 4x4 supersampled anti-aliasing at the edge.
static uint8_t circle_cov(float cx, float cy, float r, int x, int y) {
  int inside = 0;
  for (int sy = 0; sy < 4; sy++)
    for (int sx = 0; sx < 4; sx++) {
      float dx = x + (sx + 0.5f) / 4.f - cx;
      float dy = y + (sy + 0.5f) / 4.f - cy;
      if (dx * dx + dy * dy <= r * r)
        inside++;
    }
  return (uint8_t)(inside * 15 / 16);
}

static void fill_circle(int cx, int cy, int r, uint16_t c) {
  for (int y = cy - r - 1; y <= cy + r + 1; y++) {
    if (y < s_y0 || y >= s_y0 + STRIP_H)
      continue;
    for (int x = cx - r - 1; x <= cx + r + 1; x++)
      px_blend(x, y, c, circle_cov(cx + 0.5f, cy + 0.5f, (float)r, x, y));
  }
}

static void fill_round_rect(int x, int y, int w, int h, int r, uint16_t c) {
  if (y + h <= s_y0 || y >= s_y0 + STRIP_H)
    return;
  fill_rect(x + r, y, w - 2 * r, h, c);
  fill_rect(x, y + r, r, h - 2 * r, c);
  fill_rect(x + w - r, y + r, r, h - 2 * r, c);
  // corners
  const int cxs[2] = {x + r, x + w - r};
  const int cys[2] = {y + r, y + h - r};
  for (int i = 0; i < 2; i++)
    for (int j = 0; j < 2; j++) {
      int qx0 = i == 0 ? x : x + w - r;
      int qy0 = j == 0 ? y : y + h - r;
      for (int yy = qy0; yy < qy0 + r; yy++) {
        if (yy < s_y0 || yy >= s_y0 + STRIP_H)
          continue;
        for (int xx = qx0; xx < qx0 + r; xx++)
          px_blend(xx, yy, c, circle_cov((float)cxs[i], (float)cys[j], (float)r, xx, yy));
      }
    }
}

// ---------------------------------------------------------------- text
static uint32_t utf8_next(const char *&s) {
  const uint8_t *p = (const uint8_t *)s;
  uint32_t c = *p;
  int n = 0;
  if (c < 0x80) {
    n = 1;
  } else if ((c & 0xE0) == 0xC0) {
    c = ((c & 0x1F) << 6) | (p[1] & 0x3F);
    n = 2;
  } else if ((c & 0xF0) == 0xE0) {
    c = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    n = 3;
  } else if ((c & 0xF8) == 0xF0) {
    c = ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
    n = 4;
  } else {
    n = 1;
    c = '?';
  }
  for (int i = 1; i < n; i++)
    if (p[i] == 0)
      return 0; // truncated sequence
  s += n;
  return c;
}

static const Glyph *find_glyph(const Font &f, uint32_t cp) {
  for (int i = 0; i < f.count; i++)
    if (f.glyphs[i].codepoint == cp)
      return &f.glyphs[i];
  if (cp != '?')
    return find_glyph(f, '?');
  return nullptr;
}

static int text_width(const Font &f, const std::string &s) {
  int w = 0;
  const char *p = s.c_str();
  while (*p) {
    uint32_t cp = utf8_next(p);
    if (!cp)
      break;
    const Glyph *g = find_glyph(f, cp);
    if (g)
      w += g->advance;
  }
  return w;
}

// Shorten s with an ellipsis until it fits into max_w pixels.
static std::string fit_text(const Font &f, const std::string &s, int max_w) {
  if (text_width(f, s) <= max_w)
    return s;
  std::string t = s;
  while (!t.empty()) {
    // drop the last UTF-8 character
    size_t i = t.size() - 1;
    while (i > 0 && (((uint8_t)t[i]) & 0xC0) == 0x80)
      i--;
    t.resize(i);
    std::string cand = t + "…";
    if (text_width(f, cand) <= max_w)
      return cand;
  }
  return "";
}

// Draw text with its line top at y. Returns the pen x after the text.
static int draw_text(const Font &f, int x, int y, const std::string &s, uint16_t color) {
  if (y > s_y0 + STRIP_H || y + f.line_height < s_y0) {
    return x + text_width(f, s);
  }
  const char *p = s.c_str();
  while (*p) {
    uint32_t cp = utf8_next(p);
    if (!cp)
      break;
    const Glyph *g = find_glyph(f, cp);
    if (!g)
      continue;
    const int stride = (g->w + 1) / 2;
    for (int row = 0; row < g->h; row++) {
      int yy = y + g->y_off + row;
      if (yy < s_y0 || yy >= s_y0 + STRIP_H)
        continue;
      const uint8_t *src = f.bitmap + g->offset + row * stride;
      for (int col = 0; col < g->w; col++) {
        uint8_t b = src[col / 2];
        uint8_t a = (col & 1) ? (b & 0x0F) : (b >> 4);
        if (a)
          px_blend(x + g->x_off + col, yy, color, a);
      }
    }
    x += g->advance;
  }
  return x;
}

static void draw_text_centered(const Font &f, int cx, int y, const std::string &s,
                               uint16_t color) {
  draw_text(f, cx - text_width(f, s) / 2, y, s, color);
}

static void draw_text_right(const Font &f, int rx, int y, const std::string &s, uint16_t color) {
  draw_text(f, rx - text_width(f, s), y, s, color);
}

// ---------------------------------------------------------------- UI
static const uint16_t C_BG = 0x0000;
static const uint16_t C_TILE = rgb(0x1a, 0x1b, 0x22);
static const uint16_t C_DIM = rgb(0x8e, 0x90, 0x9c);
static const uint16_t C_TEXT = 0xFFFF;
static const uint16_t C_GREEN = rgb(0x3d, 0xdc, 0x84);
static const uint16_t C_BLUE = rgb(0x4f, 0x8c, 0xff);
static const uint16_t C_ORANGE = rgb(0xff, 0x9f, 0x1c);
static const uint16_t C_RED = rgb(0xff, 0x45, 0x58);
static const uint16_t C_GREY = rgb(0x60, 0x62, 0x6c);
static const uint16_t C_ACCENT = rgb(0xe6, 0x00, 0x12); // Switch red

struct Snapshot {
  SwState sw;
  bool wifi_configured, wifi_up, mqtt_configured, mqtt_up, ap_active;
  std::string ip, mac, wifi_ssid, wifi_reason;
  Tile tiles[4];
  bool info;
  bool notice;
  bool console_link;
  std::string reset_text, notice_title, notice_text, notice_hint;
  char clock[8];
  char date[32];
  bool have_time;
  int shift_x, shift_y;
};

static uint16_t state_color(SwState s) {
  switch (s) {
  case SwState::Ready:
    return C_GREEN;
  case SwState::Waking:
  case SwState::Connected:
    return C_BLUE;
  case SwState::Woken:
    return C_GREEN;
  case SwState::Pairing:
    return C_ORANGE;
  case SwState::Failed:
    return C_RED;
  default:
    return C_GREY;
  }
}

static void render_overlay(const Snapshot &s, const char *title, const char *line1,
                           const char *line2, uint16_t color) {
  const int y = 52 + s.shift_y;
  const int h = H - y - 8;
  fill_round_rect(8 + s.shift_x, y, W - 16, h, 18, C_TILE);
  const int lines = (line1 ? 1 : 0) + (line2 ? 1 : 0);
  const int content = font_big.line_height + (lines ? 14 : 0) + lines * 28;
  int ty = y + (h - content) / 2;
  draw_text_centered(font_big, W / 2 + s.shift_x, ty, title, color);
  ty += font_big.line_height + 14;
  if (line1) {
    draw_text_centered(font_small, W / 2 + s.shift_x, ty, line1, C_TEXT);
    ty += 28;
  }
  if (line2)
    draw_text_centered(font_small, W / 2 + s.shift_x, ty, line2, C_DIM);
}

static void render_scene(const Snapshot &s) {
  const int sx = s.shift_x, sy = s.shift_y;
  fill_rect(0, s_y0, W, STRIP_H, C_BG);

  // ---- status bar
  fill_circle(22 + sx, 22 + sy, 8, state_color(s.sw));
  int x = draw_text(font_status, 40 + sx, 8 + sy, "Switch 2", C_TEXT);
  draw_text(font_status, x + 10, 8 + sy, sw_state_text(s.sw), C_DIM);

  int rx = W - 16 + sx;
  if (s.have_time) {
    draw_text_right(font_status, rx, 8 + sy, s.clock, C_TEXT);
    rx -= text_width(font_status, s.clock) + 16;
  }
  uint16_t net_c = s.mqtt_up ? C_GREEN : (s.wifi_up ? C_ORANGE : C_RED);
  fill_circle(rx - 6, 22 + sy, 5, net_c);

  // ---- main area
  if (s.ap_active && !s.wifi_up && s.sw != SwState::Waking && s.sw != SwState::Connected) {
    std::string l2 = s.wifi_configured
                         ? "„" + s.wifi_ssid + "“: " +
                               (s.wifi_reason.empty() ? std::string("keine Verbindung")
                                                      : s.wifi_reason)
                         : std::string("Kein Passwort nötig");
    render_overlay(s, "WLAN einrichten", "„Switch2Wake-Setup“ verbinden → 192.168.4.1",
                   fit_text(font_small, l2, W - 60).c_str(), C_ORANGE);
    return;
  }
  if (s.notice && s.sw != SwState::Waking && s.sw != SwState::Connected) {
    render_overlay(s, s.notice_title.c_str(), fit_text(font_small, s.notice_text, W - 60).c_str(),
                   fit_text(font_small, s.notice_hint, W - 60).c_str(), C_RED);
    return;
  }
  if (s.info) {
    std::string l1 = "IP " + (s.ip.empty() ? std::string("–") : s.ip) + "   MAC " + s.mac;
    render_overlay(s, APP_NAME " " APP_VERSION, l1.c_str(),
                   "BOOT: wecken · andere Taste: koppeln", C_TEXT);
    return;
  }
  switch (s.sw) {
  case SwState::Pairing:
    render_overlay(s, "Kopplungsmodus", "Switch 2: Controller › Griff/Reihenfolge ändern",
                   s.console_link ? "Switch verbunden – Kopplung läuft…"
                                  : "Warte auf die Switch… (WLAN pausiert)",
                   C_ORANGE);
    return;
  case SwState::Waking:
    render_overlay(s, "Switch wird geweckt…", nullptr, nullptr, C_BLUE);
    return;
  case SwState::Connected:
    render_overlay(s, "Switch ist wach", "Verbindung wird wieder freigegeben…", nullptr, C_BLUE);
    return;
  case SwState::Woken:
    render_overlay(s, "Switch ist an ✓", "Viel Spaß!", nullptr, C_GREEN);
    return;
  case SwState::Failed:
    render_overlay(s, "Keine Antwort", "Switch im Dock? Notfalls neu koppeln",
                   "(BOOT 3 s gedrückt halten)", C_RED);
    return;
  default:
    break;
  }
  if (!s.wifi_up) {
    std::string l2 = "„" + s.wifi_ssid + "“ · Einrichtungs-WLAN nach 1 Min.";
    render_overlay(s, "Kein WLAN", s.wifi_reason.empty() ? "Verbinde…" : s.wifi_reason.c_str(),
                   fit_text(font_small, l2, W - 60).c_str(), C_ORANGE);
    return;
  }
  if (!s.mqtt_configured) {
    std::string l1 = "MQTT einrichten: http://" + s.ip;
    render_overlay(s, "Fast fertig", l1.c_str(), "im Browser öffnen", C_ORANGE);
    return;
  }

  bool any = false;
  for (const auto &t : s.tiles)
    any |= t.used;

  if (!any) {
    // idle screen: big clock
    if (s.have_time) {
      draw_text_centered(font_huge, W / 2 + sx, 70 + sy, s.clock, C_TEXT);
      draw_text_centered(font_small, W / 2 + sx, 160 + sy, s.date, C_DIM);
    }
    if (s.sw == SwState::NotPaired)
      draw_text_centered(font_small, W / 2 + sx, 198 + sy,
                         "Noch nicht gekoppelt – zweite Taste drücken", C_ORANGE);
    return;
  }

  // 2 x 2 tiles
  const int top = 48, m = 8;
  const int tw = (W - 3 * m) / 2;
  const int th = (H - top - 2 * m) / 2;
  for (int i = 0; i < 4; i++) {
    const Tile &t = s.tiles[i];
    int tx = m + (i % 2) * (tw + m) + sx;
    int ty = top + (i / 2) * (th + m) + sy;
    if (ty + th <= s_y0 || ty >= s_y0 + STRIP_H)
      continue;
    fill_round_rect(tx, ty, tw, th, 14, C_TILE);
    if (!t.used)
      continue;
    draw_text(font_small, tx + 14, ty + 8, fit_text(font_small, t.title, tw - 28), C_DIM);
    // value: big font, or a smaller one if it would not fit
    if (text_width(font_big, t.value) <= tw - 28)
      draw_text(font_big, tx + 14, ty + 30, t.value, t.color);
    else
      draw_text(font_mid, tx + 14, ty + 36, fit_text(font_mid, t.value, tw - 28), t.color);
  }
}

static void take_snapshot(Snapshot &s) {
  {
    std::lock_guard<std::mutex> lk(g_app.m);
    s.sw = g_app.sw;
    s.wifi_configured = g_app.wifi_configured;
    s.wifi_up = g_app.wifi_up;
    s.mqtt_configured = g_app.mqtt_configured;
    s.mqtt_up = g_app.mqtt_up;
    s.ap_active = g_app.ap_active;
    s.wifi_ssid = g_app.wifi_ssid;
    s.wifi_reason = g_app.wifi_reason;
    s.ip = g_app.ip;
    s.mac = g_app.mac;
    for (int i = 0; i < 4; i++)
      s.tiles[i] = g_app.tiles[i];
    s.info = esp_timer_get_time() < g_app.info_until_us;
    s.notice = esp_timer_get_time() < g_app.notice_until_us;
    s.reset_text = g_app.reset_text;
    s.notice_title = g_app.notice_title;
    s.console_link = g_app.console_link;
    s.notice_text = g_app.notice_text;
    s.notice_hint = g_app.notice_hint;
  }
  time_t now = time(nullptr);
  struct tm tm;
  localtime_r(&now, &tm);
  s.have_time = tm.tm_year > (2024 - 1900);
  strftime(s.clock, sizeof(s.clock), "%H:%M", &tm);
  static const char *days[] = {"Sonntag", "Montag", "Dienstag", "Mittwoch",
                               "Donnerstag", "Freitag", "Samstag"};
  static const char *months[] = {"Januar", "Februar", "März", "April", "Mai", "Juni", "Juli",
                                 "August", "September", "Oktober", "November", "Dezember"};
  snprintf(s.date, sizeof(s.date), "%s, %d. %s", days[tm.tm_wday], tm.tm_mday,
           months[tm.tm_mon]);
  // Burn-in protection: move the whole picture by a few pixels every 5 minutes.
  static const int8_t offs[8][2] = {{0, 0}, {2, 1}, {3, 0}, {2, -1}, {0, -1}, {-2, -1}, {-3, 0}, {-2, 1}};
  int slot = (int)((now / 300) % 8);
  s.shift_x = offs[slot][0];
  s.shift_y = offs[slot][1];
}

static void redraw() {
  Snapshot s;
  take_snapshot(s);
  for (s_y0 = 0; s_y0 < H; s_y0 += STRIP_H) {
    render_scene(s);
    // panel expects big-endian RGB565
    for (int i = 0; i < W * STRIP_H; i++)
      s_strip[i] = (uint16_t)((s_strip[i] << 8) | (s_strip[i] >> 8));
    lcd_window(0, s_y0, W - 1, s_y0 + STRIP_H - 1);
    lcd_push(s_strip, W * STRIP_H);
  }
}

void ui_mark_dirty() {
  s_dirty = true;
  if (s_ui_task)
    xTaskNotifyGive(s_ui_task);
}

static void ui_task(void *) {
  char last_clock[8] = "";
  bool last_info = false;
  bool first = true;
  while (true) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    // redraw on demand, when the minute changes or the info overlay expires
    time_t now = time(nullptr);
    struct tm tm;
    localtime_r(&now, &tm);
    char clk[8];
    strftime(clk, sizeof(clk), "%H:%M", &tm);
    bool info;
    {
      std::lock_guard<std::mutex> lk(g_app.m);
      info = esp_timer_get_time() < g_app.info_until_us ||
             esp_timer_get_time() < g_app.notice_until_us;
    }
    if (s_dirty.exchange(false) || strcmp(clk, last_clock) != 0 || info != last_info) {
      strcpy(last_clock, clk);
      last_info = info;
      redraw();
      if (first) {
        first = false;
        s_first_frame_done = true;
        if (s_pending_brightness < 0) {
          std::lock_guard<std::mutex> lk(g_app.m);
          s_pending_brightness = g_app.brightness;
        }
      }
    }
    int b = s_pending_brightness.exchange(-1);
    if (b >= 0 && s_first_frame_done)
      lcd_cmd1(0x51, (uint8_t)b);
    else if (b >= 0)
      s_pending_brightness = b; // keep until the first frame is on screen
  }
}

void ui_task_start() { xTaskCreatePinnedToCore(ui_task, "ui", 6144, nullptr, 3, &s_ui_task, 0); }
