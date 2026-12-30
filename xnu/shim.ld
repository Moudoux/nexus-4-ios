/* Code goes into padding inside the kernel's text (stays executable), except for the
 * storage driver, which has a place of its own; data goes behind the kernel. Anything not listed is an error: a section the linker places itself
 * could land on live kernel code. */
SECTIONS
{
    .driver DRIVER_BASE : { *storage.o(.text*) *emmc.o(.text*) *display.o(.text*) *screen_table.o(.text*) *keystore.o(.text*) *caches.o(.text*) *processes.o(.text*) *speed.o(.text*) *touch.o(.text*) *buttons.o(.text*) *i2c.o(.text*) *light.o(.text*) *battery.o(.text*)
        *gpu.o(.text*) *gpu_run.o(.text*) *gpu_queue.o(.text*) *gpu_client.o(.text*) }
    .text TEXT_BASE : { *(.text*) *(.glue_7*) *(.vfp11_veneer) *(.v4_bx) *(.iplt) }
    .data DATA_BASE : { *(.first) *(.rodata*) *(.data*) *(.bss*) *(COMMON) *(.igot.plt) BYTE(0) }
    .rel.iplt 0 : { *(.rel.iplt) }
    .symtab 0 : { *(.symtab) }
    .strtab 0 : { *(.strtab) }
    .shstrtab 0 : { *(.shstrtab) }
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.ARM.attributes) *(.comment) *(.note*) *(.debug*) }
}
