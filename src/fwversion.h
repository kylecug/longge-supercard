#ifndef _FWVERSION_H_
#define _FWVERSION_H_

// Version text: this fork's version (CUSTOM_VERSION 55 shows as v0.55) and the SuperFW release
// it is based on. CUSTOM_VERSION is in the Makefile ("make bump-version" adds one).
#define FW_VERSION_FMT   "v0.%u (based on SuperFW %lu.%lu)"
#define FW_VERSION_ARGS  (unsigned)CUSTOM_VERSION, (unsigned long)(VERSION_WORD >> 16), \
                         (unsigned long)(VERSION_WORD & 0xFFFF)

#endif
