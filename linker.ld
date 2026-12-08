ENTRY(_start)
SECTIONS
{
    . = 1M;

    .text : ALIGN(4K) {
        KEEP(*(.multiboot_header))
        *(.text*)
    }

    .rodata : ALIGN(4K) {
        *(.rodata*)
    }

    .data : ALIGN(4K) {
        *(.data*)
    }

    /* ring-3 plumbing (GDT, IDT, TSS, entry stack): must stay under
       4 MiB, the kernel part every program's page tables keep (cpu.h) */
    .lowbss (NOLOAD) : ALIGN(4K) {
        *(.bss.low*)
    }
    __low_end = .;
    ASSERT(__low_end <= 0x400000, "low kernel data must stay under 4 MiB")

    .bss : ALIGN(4K) {
        *(COMMON)
        *(.bss*)
    }

    __kernel_end = ALIGN(4K);

    /DISCARD/ : {
        *(.eh_frame*) *(.note*) *(.comment)
    }
}
