/*
 * Longge SC rescue loader (src/rescue): runs from EWRAM, stage0.S copies it there.
 * The IWRAM code is copied by crt0.S. The binary must fit the first flash sector (128KiB)
 * together with stage0 (checked when stage0 is linked).
 */

OUTPUT_FORMAT("elf32-littlearm")
OUTPUT_ARCH(arm)
ENTRY(_start)

MEMORY {
    EWRAM : ORIGIN = 0x02000000, LENGTH = 240K
    IWRAM : ORIGIN = 0x03000000, LENGTH = 16K
}

SECTIONS
{
    .crt0 : { KEEP(*(.crt0)) } > EWRAM

    .text : ALIGN(4)
    {
        *(.text)
        *(.text*)
        *(.glue_7) *(.glue_7t)
        *(.gnu.linkonce.t.*)
    } > EWRAM

    .rodata : ALIGN(4)
    {
        *(.rodata)
        *(.rodata*)
        *(.ARM.exidx*)
    } > EWRAM

    .data : ALIGN(4)
    {
        *(.data)
        *(.data*)
        *(.ewram*)
        . = ALIGN(4);
    } > EWRAM

    .iwram : ALIGN(4)
    {
        __iwram_start = .;
        *(.iwram*)
        . = ALIGN(4);
        __iwram_end = .;
    } > IWRAM AT > EWRAM
    __iwram_lma = LOADADDR(.iwram);
    __payload_end = __iwram_lma + SIZEOF(.iwram);

    .bss ALIGN(__payload_end, 4) (NOLOAD) :
    {
        __bss_start = .;
        *(.bss)
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > EWRAM
}
