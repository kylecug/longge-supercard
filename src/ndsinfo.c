// Longge SC: reads what the NDS launcher passed at boot (see ndshandoff.h) and keeps the NDS
// clock going from it, for the game clock (RTC) and the dates of the files written.

#include <string.h>
#include "common.h"
#include "compiler.h"
#include "util.h"
#include "ndsinfo.h"
#include "fatfs/ff.h"

#define TM2D   (*(volatile uint16_t*)0x04000108)
#define TM2CNT (*(volatile uint16_t*)0x0400010A)

// From the switch to the firmware: the GBA BIOS start up (logo) and the jump to the firmware.
#define SWITCH_SECS   3
t_nds_info nds_info __attribute__((section(".ewram")));

SIZE_OPT void nds_handoff_read(void) {
  volatile t_lg_handoff *h = (volatile t_lg_handoff*)LGH_ADDR;
  // The launcher's test blocks: how much of each is still as written (then they are cleared)
  static const uint32_t canaries[3] = { LGH_CANARY_A, LGH_CANARY_B, LGH_CANARY_C };
  for (unsigned b = 0; b < 3; b++) {
    volatile uint16_t *c = (volatile uint16_t*)canaries[b];
    unsigned good = 0;
    if (c[0] == LGH_CANARY_TAG) {
      for (unsigned i = 2; i < LGH_CANARY_HW; i++)
        good += c[i] == lgh_canary(i, c[1]);
      c[0] = 0;
    }
    nds_info.d_can[b] = good;
  }
  nds_info.d_magic = h->magic;
  nds_info.d_sum = h->checksum;
  nds_info.d_calc = lgh_checksum((volatile uint32_t*)h, sizeof(t_lg_handoff) / 4);
  if (h->magic != LGH_MAGIC) {
    // No block from the launcher: maybe the in-game menu left the clock on its way here
    volatile t_lg_clock *c = (volatile t_lg_clock*)LGT_ADDR;
    if (c->magic == LGT_MAGIC) {
      const uint32_t ts = c->ts;
      const bool good = c->check == (ts ^ LGT_MAGIC ^ 0xA5A5A5A5u) && ts && ts < 3155760000u;
      c->magic = 0;
      if (good) {
        nds_info.ts = ts;
        nds_info.time_ok = true;
        nds_info.from_menu = true;
        TM2CNT = 0; TM2D = 0; TM2CNT = 0x83;
      }
    }
    return;
  }
  const bool ok = h->version == LGH_VERSION && h->size == sizeof(t_lg_handoff) &&
                  h->checksum == nds_info.d_calc;
  h->magic = 0;     // Read once: a reboot or the next power on doesn't see it again
  if (!ok)
    return;

  nds_info.valid = true;
  // (up to 2099-12-31)
  if ((h->flags & LGH_FLAG_TIME) && h->ts < 3155760000u) {
    nds_info.ts = h->ts;
    nds_info.time_ok = true;
    // Times the boot (logo, SD card) until frames are counted: 16384 ticks a second, up to 4s.
    TM2CNT = 0; TM2D = 0; TM2CNT = 0x83;
  }
}

SIZE_OPT void nds_handoff_irq_ready(void) {
  if (!nds_info.time_ok)
    return;
  // (the reset of the in-game menu skips the BIOS logo: no switch time to add)
  nds_info.pre_secs = (nds_info.from_menu ? 0 : SWITCH_SECS) + (TM2D + 8192) / 16384;
  TM2CNT = 0;
  nds_info.base_frame = frame_count;
}

NOINLINE SIZE_OPT uint32_t nds_time_now(void) {
  // 59.7275 frames a second: 1/59.7275 = 1/60 + 1/13140 (close enough)
  const unsigned fr = frame_count - nds_info.base_frame;
  return nds_info.ts + nds_info.pre_secs + fr / 60 + fr / 13140;
}

// FatFs file dates: the NDS clock when the launcher passed it, otherwise a fixed date.
SIZE_OPT DWORD get_fattime(void) {
  if (!nds_info.time_ok)
    return (DWORD)(2024 - 1980) << 25 | (DWORD)1 << 21 | (DWORD)1 << 16;
  t_dec_date d;
  timestamp2date(nds_time_now(), &d);
  return (DWORD)(d.year + 20) << 25 | (DWORD)d.month << 21 | (DWORD)d.day << 16 |
         (DWORD)d.hour << 11 | (DWORD)d.min << 5 | (DWORD)(d.sec / 2);
}
