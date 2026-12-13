/*
 * Longge SC rescue loader: start-up (EWRAM). Called by stage0.S with
 * r0 = why (1: L held, 2: main firmware incomplete), r1 = boot mapping mode.
 */

.section .crt0, "ax"
.global _start
.arm
.cpu arm7tdmi

_start:
  mov r4, r0
  mov r5, r1

  @ System mode stack (interrupts are never enabled)
  msr cpsr_c, #0xDF
  ldr sp, =0x03007F00

  @ Clear .bss
  ldr r0, =__bss_start
  ldr r1, =__bss_end
  mov r2, #0
1:
  cmp r0, r1
  strlo r2, [r0], #4
  blo 1b

  @ Copy the IWRAM code (SD driver, CRC, SHA256)
  ldr r0, =__iwram_lma
  ldr r1, =__iwram_start
  ldr r3, =__iwram_end
1:
  cmp r1, r3
  ldrlo r2, [r0], #4
  strlo r2, [r1], #4
  blo 1b

  mov r0, r4
  mov r1, r5
  ldr r2, =rescue_main
  mov lr, pc
  bx r2
2:
  b 2b

  .ltorg
