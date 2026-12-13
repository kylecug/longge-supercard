/*
 * Longge SC rescue loader, first stage.
 *
 * This program is free software: you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 */

@ Lives in the first 128KiB of the flash (the first erase sector of the SuperChis flash), which a
@ normal firmware update never erases. The main firmware (rom_boot.S, built with IMAGE_OFF) starts
@ right after it, at 0x08020000.
@
@ At boot it hands over to the main firmware, unless L is held or the main firmware is not complete
@ (its header, written last when flashing, is missing). Then it copies the rescue program
@ (rescue.c, linked for EWRAM) to EWRAM and runs it: it flashes /longge-rescue.fw from the SD card.
@
@ Image layout (a .fw file): [this stage + rescue program, padded to 128KiB][main firmware]
@ The header below (0xC0) describes the whole file (size and checksum, patched by fw-fixer.py), so
@ older firmwares and the NDS flasher tool flash it as any other SuperFW image. The "RC" word tells
@ this layout apart.

#define MAIN_OFF         0x20000
#define WRAM_BOOTM_ADDR  0x03800000     /* IWRAM mirror on GBA, ARM7 WRAM on NDS */
#define RESCUE_ADDR      0x02000000
#define REG_KEYINPUT     0x04000130
#define KEY_L            0x200

.section    .text, "ax"
.globl _start
.globl _s0_end
.cpu        arm7tdmi
.arm

_start:
  b s0_entry

  @ Nintendo logo, title, codes and checksums (0x04 to 0xBF)
#include "gbaheader.inc"

s0_entry:
  b s0_main                    @ Must be valid code (for passme...)
  .word VERSION_WORD           @ Version (as a 32 bit word)
  .word VERSION_SLUG_WORD      @ Commit ID as 32 bits
  .word 0                      @ 32 bit firmware file size (patched): the whole image
  .ascii FW_FLAVOUR; .balign 4 @ Device variant
  .ascii "WRLD"                @ Firmware variant
  .word 0x4C470000 + CUSTOM_VERSION   @ Longge SC version: "LG" tag in the top half
  .word 0x52430000 + RESCUE_VERSION   @ "RC": rescue loader here, main firmware at 128KiB
  .fill 16, 1, 0               @ 16 byte hash (patched)
s0_magic:
  .asciz "SUPERFW~DAVIDGF"     @ Name/author

s0_main:
  mov r1, $0x04000000
  strb r1, [r1, #0x208]        @ Disable interrupts

  @ Run from IWRAM (as the main firmware does), the mapping is changed below.
  mov r0, $0x08000000
  mov r1, $WRAM_BOOTM_ADDR
  mov r2, $(1024 / 4 / 4)
  1:
    ldmia r0!, {r4, r5, r6, r7}
    stmia r1!, {r4, r5, r6, r7}
    subs r2, $1
    bne 1b

  mov r1, $(0x08000000 - WRAM_BOOTM_ADDR)
  sub pc, pc, r1
  nop

  @ Same mapping setup as the main firmware (rom_boot.S), so its header can be read
  #ifdef SUPERCHIS_IO
  mov r0, $0x0A000000
  mov r1, $0x5A
  orr r1, $0xA500
  mov r2, $8
  mov r3, $0x100
1:
    strh r1, [r0, #-2]
    strh r1, [r0, #-2]
    strh r3, [r0, #-2]
    subs r2, $1
    bne 1b
  #endif

  @ Running from the flash (0x4) or from SDRAM (0x5, chain-loaded)? Kept in r12.
  mov r0, $0x08000000
  mov r1, $(32 / 4 - 1)
  mov r12, $0x4
  ldmia r0, {r2-r5}
  1:
    add r0, $(4*1024*1024)
    ldmia r0, {r6-r9}
    cmp   r2, r6
    cmpeq r3, r7
    cmpeq r4, r8
    cmpeq r5, r9
    movne r12, $0x5
    subs r1, $1
    bne 1b

  mov r0, $0x0A000000
  mov r1, $0x5A
  orr r1, $0xA500
  strh r1, [r0, #-2]
  strh r1, [r0, #-2]
  strh r12, [r0, #-2]
  strh r12, [r0, #-2]

  @ NDS (EWRAM is not mirrored at 256KiB there): no rescue mode, boot the main firmware.
  mov r0, $0x02000000
  add r1, r0, $(256*1024)
  str r0, [r0]
  str r1, [r1]
  ldr r0, [r0]
  ldr r1, [r1]
  cmp r0, r1
  bne go_main

  @ L held: rescue mode
  ldr r0, =REG_KEYINPUT
  ldrh r1, [r0]
  mov r0, $1
  tst r1, $KEY_L
  beq go_rescue

  @ Main firmware complete? Its header (with the magic) is written last.
  ldr r0, =(0x08000000 + MAIN_OFF + 0xF0)
  adr r1, s0_magic             @ (the copy in IWRAM)
  ldmia r0, {r2-r5}
  ldmia r1, {r6-r9}
  cmp   r2, r6
  cmpeq r3, r7
  cmpeq r4, r8
  cmpeq r5, r9
  mov r0, $2
  bne go_rescue

go_main:
  ldr pc, =(0x08000000 + MAIN_OFF)

go_rescue:
  @ Copy the rescue program to EWRAM and run it: r0 = why (1: L held, 2: no main firmware),
  @ r1 = where this image runs from (0x4 flash, 0x5 SDRAM)
  ldr r2, =rescue_payload
  ldr r3, =rescue_payload_end
  mov r4, $RESCUE_ADDR
  1:
    ldmia r2!, {r5, r6, r7, r8}
    stmia r4!, {r5, r6, r7, r8}
    cmp r2, r3
    blo 1b
  mov r1, r12
  mov r2, $RESCUE_ADDR
  bx r2

  .ltorg
_s0_end:

  .balign 16
rescue_payload:
  .incbin "rescue.payload"
  .balign 16
rescue_payload_end:
