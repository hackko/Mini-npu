/* link.ld - firmware layout in main RAM (see npu_map.h)
 *   0x0000 - 0x5FFF  code + rodata + data + bss
 *   0x6000 - 0x7FFF  stack (grows down from 0x8000)
 *   0x8000 -         queues and host data buffers (not owned by the linker)
 */
OUTPUT_ARCH(riscv)
ENTRY(_start)

MEMORY
{
    FW (rwx) : ORIGIN = 0x00000000, LENGTH = 0x6000
}

SECTIONS
{
    .text : {
        *(.text.start)
        *(.text .text.*)
    } > FW

    .rodata : { *(.rodata .rodata.* .srodata .srodata.*) } > FW
    .data   : { *(.data .data.* .sdata .sdata.*) } > FW

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.* .sbss .sbss.* COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > FW
}
