// Draws a "span rows" image (see tools/longge/gen.py) into an 8 bit 240 pixel wide frame
// buffer in VRAM (16 bit writes only). Colors are palette indices 1..7, 0 is transparent.
#ifndef _SPANIMG_H_
#define _SPANIMG_H_

static inline void spanimg_pixel(volatile uint8_t *fb, unsigned x, unsigned y, unsigned c) {
  volatile uint16_t *p = (volatile uint16_t*)&fb[(y * 240 + x) & ~1U];
  *p = (x & 1) ? ((*p & 0x00FF) | (c << 8)) : ((*p & 0xFF00) | c);
}

static void spanimg_draw(const uint8_t *p, volatile uint8_t *fb, unsigned dx, unsigned dy) {
  const unsigned x0 = p[0] + dx;
  unsigned y = p[1] + dy;
  p += 3;
  for (unsigned h = p[-1]; h; h--, y++) {
    unsigned x = x0;
    for (unsigned n = *p++; n; n--) {
      const unsigned t = *p++, c = t >> 5, len = (t & 31) + 1;
      if (c)
        for (unsigned i = 0; i < len; i++)
          spanimg_pixel(fb, x + i, y, c);
      x += len;
    }
  }
}

#endif
