/* A program's layout: at 4 MiB, each kind of section on pages of its own, so
 * the kernel can give code execute and nothing else write, and data write
 * and nothing else execute. */
ENTRY(_start)

SECTIONS
{
    . = 0x400000;
    .text   : ALIGN(4096) { *(.text .text.*) }
    .rodata : ALIGN(4096) { *(.rodata .rodata.*) }
    .data   : ALIGN(4096) { *(.data .data.*) }
    .bss    : ALIGN(16)   { *(.bss .bss.*) *(COMMON) }
    /DISCARD/ : { *(.comment) *(.note .note.*) *(.eh_frame .eh_frame_hdr) }
}
