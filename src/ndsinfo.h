// Longge SC: what the NDS launcher passed at boot (see ndshandoff.h).

#ifndef _NDSINFO_H_
#define _NDSINFO_H_

#include <stdint.h>
#include <stdbool.h>
#include "ndshandoff.h"

typedef struct {
  bool valid;               // The launcher passed a good block at this boot (its rows stay in the SDRAM)
  bool time_ok;             // ... with the NDS clock in it
  bool from_menu;           // the clock came from the in-game menu's restart, not from the launcher
  uint32_t ts;              // NDS clock at the switch (seconds since 2000)
  uint32_t pre_secs;        // Seconds from the switch to the V-blank counter start (estimated)
  unsigned base_frame;      // frame_count when the counter started
  // What was found at boot, for the NDS info page when no good block came (debugging aid)
  uint32_t d_magic, d_sum, d_calc;
  uint16_t d_can[3];        // Halfwords of each test block still as written (0: no tag)
} t_nds_info;

extern t_nds_info nds_info;

// At boot, with the SDRAM mapped writable and the SD interface off: reads and clears the block.
void nds_handoff_read(void);
// Once the V-blank interrupt counts frames.
void nds_handoff_irq_ready(void);
// NDS clock now (seconds since 2000), only when nds_info.time_ok.
uint32_t nds_time_now(void);

#endif
