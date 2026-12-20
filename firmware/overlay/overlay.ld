ENTRY(Reset_Handler)
MEMORY
{
    FLASH (rx)  : ORIGIN = 0x00000000, LENGTH = 256K
    SLOT  (rwx) : ORIGIN = 0x20000000, LENGTH = 1K
    RAM   (rw)  : ORIGIN = 0x20000400, LENGTH = 63K
}

__initial_msp = ORIGIN(RAM) + LENGTH(RAM);
SECTIONS
{
    .isr_vector ORIGIN(FLASH) : { KEEP(*(.isr_vector)) } > FLASH
    .text :
    {
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
    } > FLASH
    .ARM.exidx : { *(.ARM.exidx*) } > FLASH
    .data :
    {
        __data_start = .;
        *(.data .data.*)
        . = ALIGN(4);
        __data_end = .;
    } > RAM AT > FLASH
    __data_load = LOADADDR(.data);
    .bss (NOLOAD) :
    {
        __bss_start = .;
        *(.bss .bss.* COMMON)
        . = ALIGN(8);
        __bss_end = .;
    } > RAM AT > RAM

    /* Два VMA совпадают. LMA следуют за образом .data во Flash. */
    __slot = ORIGIN(SLOT);
    OVERLAY __slot : NOCROSSREFS AT (LOADADDR(.data) + SIZEOF(.data))
    {
        .spread { KEEP(*(.bank_spread)) . = ALIGN(4); }
        .bounce { KEEP(*(.bank_bounce)) . = ALIGN(4); }
    } > SLOT
    __load_spread = LOADADDR(.spread);
    __load_bounce = LOADADDR(.bounce);
    __size_spread = SIZEOF(.spread);
    __size_bounce = SIZEOF(.bounce);
    /DISCARD/ : { *(.note.GNU-stack) *(.comment) }
}
ASSERT(__size_spread > 0 && __size_bounce > 0, "Missing overlay bank")
ASSERT(__load_bounce + __size_bounce <= LENGTH(FLASH), "Flash overflow")
ASSERT(__bss_end <= __initial_msp - 2048, "MSP overlap")
