ENTRY(Reset_Handler)

MEMORY
{
    FLASH (rx)  : ORIGIN = 0x00000000, LENGTH = 256K
    RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 64K
}

__msp_bytes = 2048;
__initial_msp = ORIGIN(RAM) + LENGTH(RAM);
__msp_limit = __initial_msp - __msp_bytes;

SECTIONS
{
    .isr_vector ORIGIN(FLASH) : { KEEP(*(.isr_vector)) } > FLASH
    .text :
    {
        *(.text .text.*)
        *(.rodata .rodata.*)
        *(.ARM.extab*)
        . = ALIGN(4);
    } > FLASH
    .ARM.exidx :
    {
        __exidx_start = .;
        *(.ARM.exidx*)
        __exidx_end = .;
    } > FLASH

    .data :
    {
        . = ALIGN(4);
        __data_start = .;
        *(.data .data.*)
        . = ALIGN(4);
        __data_end = .;
    } > RAM AT > FLASH
    __data_load = LOADADDR(.data);
    __flash_used = __data_load + SIZEOF(.data) - ORIGIN(FLASH);

    .bss (NOLOAD) :
    {
        . = ALIGN(8);
        __bss_start = .;
        *(.bss .bss.* COMMON)
        . = ALIGN(8);
        __bss_end = .;
    } > RAM
    __ram_used = __bss_end - ORIGIN(RAM) + __msp_bytes;
    .msp __msp_limit (NOLOAD) : { . += __msp_bytes; } > RAM

    /DISCARD/ : { *(.note.GNU-stack) *(.comment) }
}

ASSERT(SIZEOF(.isr_vector) == 320, "Wrong vector count")
ASSERT(__bss_end <= __msp_limit, "Static data overlaps exception stack")
ASSERT(__flash_used <= 128K, "Flash budget exceeded")
ASSERT(__ram_used <= 48K, "RAM budget exceeded")
