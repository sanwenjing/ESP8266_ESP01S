// 自动生成，勿手改：python tools/gen_cnfont.py
#pragma once
#include <stdint.h>

#define CN_FONT_H 15

typedef struct {
  uint32_t cp;   // Unicode
  uint8_t w;     // 位图宽（像素）
  uint8_t adv;   // 步进宽（像素）
  uint32_t off;  // 在 CN_BLOB 里的偏移（全量字库超 64KB，必须 32 位）
} CnGlyph;

extern const CnGlyph CN_GLYPHS[];
extern const uint16_t CN_GLYPHS_COUNT;
extern const uint8_t CN_BLOB[];
