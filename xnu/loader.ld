ENTRY(_start)
SECTIONS
{
    . = 0x80208000;
    .text : { *(.text.start) *(.text*) *(.rodata*) }
    .data : { *(.data*) . = ALIGN(4); }
    _image_end = .;
    .bss (NOLOAD) : { . = ALIGN(16); _bss_start = .; *(.bss*) *(COMMON) . = ALIGN(16); _bss_end = .; }
    . += 0x8000;
    _stack_top = .;
    ASSERT(_stack_top <= 0x80240000, "loader runs into the payload")
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.attributes) *(.comment) *(.note*) *(.eh_frame*) }
}
