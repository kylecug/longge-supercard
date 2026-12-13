/*
 * Longge SC rescue loader, first stage (src/rescue/stage0.S) plus the rescue program:
 * they must fit the first flash sector (128KiB), the main firmware starts right after it.
 */

OUTPUT_FORMAT("elf32-littlearm")
OUTPUT_ARCH(arm)
ENTRY(_start)

MEMORY {
    ROM   : ORIGIN = 0x08000000, LENGTH = 128K
}

/* The first stage is copied to IWRAM (1KiB) before the mapping is changed */
ASSERT(_s0_end - _start <= 1024, "Rescue stage0 exceeds 1KiB")

SECTIONS
{
    .text : ALIGN(4)
    {
        *(.text)
    } > ROM
}
