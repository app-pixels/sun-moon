// Anti-aliased glyph font format for the smartwatch segmented theme.
// Each glyph is an 8-bit coverage map (0..255) blended over the background,
// giving smooth, vector-like edges that 1-bit GFX fonts can't.
#pragma once
#include <stdint.h>

struct AAGlyph {
    uint32_t off;          // byte offset into the alpha array
    uint8_t  w, h;         // coverage-map dimensions
    uint8_t  adv;          // x advance
    int8_t   xoff, yoff;   // offset from pen (baseline) to top-left
};

struct AAFont {
    const uint8_t  *alpha;   // concatenated w*h coverage maps
    const AAGlyph  *glyphs;
    uint8_t         first, last;
    uint8_t         yadv;
};
