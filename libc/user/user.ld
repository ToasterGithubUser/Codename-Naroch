/* Link freestanding user programs as fixed-address ELF32/i386 executables. */
OUTPUT_FORMAT(elf32-i386)
ENTRY(_start)

/* Separate executable/read-only and writable load segments. */
PHDRS
{
    text PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
}

SECTIONS
{
    /* Fixed user virtual address base; text, rodata, and data are page-aligned. */
    . = 0x40000000;

    .text : ALIGN(0x1000)
    {
        KEEP(*(.text.start))
        *(.text .text.*)
    } :text

    .rodata : ALIGN(0x1000)
    {
        *(.rodata .rodata.*)
    } :text

    . = ALIGN(0x1000);
    .data :
    {
        *(.data .data.*)
        /* Ensure the writable load segment exists even without initialized data. */
        BYTE(0)
    } :data

    .bss (NOLOAD) :
    {
        *(.bss .bss.*)
        *(COMMON)
    } :data

    .preinit_array :
    {
        /* Retain preinitializers and expose their bounds to the runtime. */
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array))
        PROVIDE_HIDDEN(__preinit_array_end = .);
    } :data

    .init_array :
    {
        PROVIDE_HIDDEN(__init_array_start = .);
        /* Preserve constructor priority order for runtime initialization. */
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
        PROVIDE_HIDDEN(__init_array_end = .);
    } :data

    .fini_array :
    {
        PROVIDE_HIDDEN(__fini_array_start = .);
        /* Runtime consumes this array in reverse order during termination. */
        KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*)))
        KEEP(*(.fini_array))
        PROVIDE_HIDDEN(__fini_array_end = .);
    } :data

    end = .;

    /DISCARD/ :
    {
        /* Omit comments, unwind data, and notes unsupported by this runtime. */
        *(.comment)
        *(.eh_frame .eh_frame.*)
        *(.note .note.*)
    }
}
