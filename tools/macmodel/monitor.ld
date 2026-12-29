/* The Mac model's monitor, linked where it copies itself from QEMU's flash: 64 MB into the board's
   own RAM, above the devicetree QEMU leaves at its start. See README.md. */
ENTRY(_start)
SECTIONS
{
    . = 0x44000000;
    __image_start = .;
    .text : { *(.text.start) *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data : { *(.data .data.*) . = ALIGN(16); }
    __image_end = .;
    .bss : { *(.bss .bss.*) *(COMMON) . = ALIGN(16); }
    __bss_end = .;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.ARM.exidx*) }
}
