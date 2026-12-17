// Longge SC: what the NDS launcher (Longge DS, kylecug/longge-ds-launcher) passes to the
// firmware when it boots the Supercard in GBA mode. Keep in step with common/longgeHandoff.h
// in the launcher.
//
// The launcher writes the block into the Supercard SDRAM (mode 0xA55A: SDRAM, writable, SD
// interface off), puts the card back in flash mode and switches the console to GBA mode. The
// firmware reads it once at boot (SD interface off: with it on, the upper 16MiB reads back the
// SD registers) and clears the magic, so a later power on or reboot doesn't see it again.
// The address is the end of the slot of the built-in patch database (0x09D00000, about 106KB
// used): nothing there survives the boot copy anyway.

#ifndef _NDSHANDOFF_H_
#define _NDSHANDOFF_H_

#include <stdint.h>

#define LGH_ADDR      0x09DFF000u
#define LGH_MAGIC     0x484E474Cu     // "LGNH"
#define LGH_VERSION   1

// Console kinds
#define LGH_MODEL_DS      0           // DS (or anything without the DS Lite backlight levels)
#define LGH_MODEL_DSLITE  1

#define LGH_ROWS      10

#define LGH_FLAG_TIME     0x01        // ts holds the NDS clock
#define LGH_FLAG_BORDER   0x02        // A border was drawn around the GBA picture

typedef struct {
  uint32_t magic;           // LGH_MAGIC
  uint16_t version;         // LGH_VERSION
  uint16_t size;            // sizeof(t_lg_handoff)
  uint32_t checksum;        // lgh_checksum() with this field read as 0
  uint32_t flags;           // LGH_FLAG_*
  char launcher[16];        // Launcher name and version, NUL terminated
  uint8_t model;            // LGH_MODEL_*
  uint8_t screen;           // GBA screen: 0 top, 1 bottom
  uint8_t backlight;        // DS Lite backlight level 0..3, 0xFF: none set (other consoles)
  uint8_t nds_lang;         // NDS firmware language (0 ja, 1 en, 2 fr, 3 de, 4 it, 5 es, 6 zh, 7 ko)
  uint8_t bday_month;       // 1..12 (0: unset)
  uint8_t bday_day;         // 1..31
  uint8_t theme;            // NDS favorite color 0..15
  uint8_t battery_low;      // 1: the NDS battery was low at the switch
  char name[32];            // NDS user name, UTF-8, NUL terminated
  uint32_t ts;              // NDS clock when the launcher switched: seconds since 2000-01-01 00:00
  // The rows of the firmware's "NDS info" page, UTF-8, in English and in Chinese (the firmware
  // shows the ones of its own language). A row ending in "@T" gets the NDS clock now there (as
  // the firmware keeps it).
  char rows[2][LGH_ROWS][48];
  char launch_path[256];    // Later: a game to start straight away (empty now)
} t_lg_handoff;

// Rotate-xor over the 32 bit words of the block, the checksum field counted as 0.
static inline uint32_t lgh_checksum(const volatile uint32_t *w, unsigned words) {
  uint32_t x = 0x1234567u;
  for (unsigned i = 0; i < words; i++)
    x = ((x << 5) | (x >> 27)) ^ (i == 2 ? 0 : w[i]);
  return x;
}

// The clock the in-game menu leaves when it restarts the firmware (a game's menu, "back to the
// firmware"): the firmware has lost its own count by then. Written to the SDRAM right before the
// reset (below the block above, which the launcher's rows fill up to 0x09DFF514), read and cleared
// by the firmware at boot like the block above. Not there after a power on: the SDRAM is empty.
#define LGT_ADDR      0x09DFEF00u
#define LGT_MAGIC     0x4D54474Cu     // "LGTM"
typedef struct {
  uint32_t magic;           // LGT_MAGIC
  uint32_t ts;              // The clock when the menu reset the firmware (seconds since 2000)
  uint32_t check;           // ts ^ LGT_MAGIC ^ 0xA5A5A5A5
} t_lg_clock;

// What the firmware writes when it has read the launcher's block above: the block itself stays (the in-game menu's
// restart needs its rows, name and settings again), and this says "read at an earlier boot" by the block's checksum.
// A later boot takes the block again only when the in-game menu left its clock (LGT) on the way.
#define LGS_ADDR      0x09DFEF20u
#define LGS_MAGIC     0x4E53474Cu     // "LGSN"
typedef struct {
  uint32_t magic;           // LGS_MAGIC
  uint32_t cookie;          // the checksum of the block that was read
} t_lg_seen;

// Test blocks the launcher writes next to the handoff, so the firmware can tell what became of
// the SDRAM across the switch (debugging aid). Each block: LGH_CANARY_HW halfwords, the first the
// tag, the second the seed, the rest lgh_canary(i, seed). The firmware clears the tags once read.
#define LGH_CANARY_TAG   0x4C43u
#define LGH_CANARY_HW    256
#define LGH_CANARY_A     0x09DFF600u     // Right after the handoff block
#define LGH_CANARY_B     0x08400000u     // Low SDRAM (not used while booting)
#define LGH_CANARY_C     0x09BFF000u     // High scratch, below the user patch database

static inline uint16_t lgh_canary(unsigned i, unsigned seed) {
  return (uint16_t)(i * 0x9E37u + seed * 0x3B1u + (i >> 3));
}

#endif
