#pragma once
#include <stdint.h>

typedef struct {
  uint32_t codepoint;
  uint32_t offset; // into bitmap
  uint8_t w, h;
  int8_t x_off, y_off; // relative to pen position / top of line
  uint8_t advance;
} Glyph;

typedef struct {
  const uint8_t *bitmap;
  const Glyph *glyphs;
  uint16_t count;
  uint8_t line_height;
  uint8_t ascent;
} Font;
