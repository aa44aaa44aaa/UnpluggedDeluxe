#ifndef GEM_H
#define GEM_H

#include <stdint.h>

typedef struct {
  float mMs;
  int mTick;
  uint16_t mDurationMs;
  uint16_t mDurationMsWindow; // official: mDurationMs + 94; legacy mid2rbu: durTicks
  uint16_t mDurationTicks;    // official: durTicks; legacy: 0 or 0x7FFF

  uint8_t lane : 4; // 1 = red, 2 = yellow, 4 = green, 8 = blue
  uint8_t unknown2 : 4;

  uint8_t flags_byte; // 0x08 base | 0x02 short | 0x01 hopo/alt
  uint32_t flags;     // OD (0x02000000/0x06000000) & Solo (0x08/0x18/0x28000000)

} __attribute__((__packed__)) GameGem; // Size 0x14

#endif
