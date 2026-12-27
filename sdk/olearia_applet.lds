/* Linker script for dynamically loaded Olearia (.olr) applets on STM32H750IB.
 *
 * Code (.olearia_header, .text, .rodata, .init_array) loads at 0x24040000 (224 KB AXI SRAM High).
 * Mutable state (.data, .bss) lives at 0x30008000 (256 KB RAM_D2 High).
 * Large audio buffers are allocated dynamically from the Host's 64 MB SDRAM arena.
 */

MEMORY
{
    APPLET_CODE (RX)  : ORIGIN = 0x24040000, LENGTH = 224K
    APPLET_DATA (RW)  : ORIGIN = 0x30008000, LENGTH = 256K
}

SECTIONS
{
    __olearia_code_base = ORIGIN(APPLET_CODE);

    .olearia_header :
    {
        KEEP(*(.olearia_header))
        . = ALIGN(4);
    } > APPLET_CODE

    .text :
    {
        . = ALIGN(4);
        *(.text)
        *(.text*)
        *(.rodata)
        *(.rodata*)
        *(.glue_7)
        *(.glue_7t)
        . = ALIGN(4);
    } > APPLET_CODE

    .init_array :
    {
        . = ALIGN(4);
        __olearia_init_array_start = .;
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array*))
        __olearia_init_array_end = .;
        . = ALIGN(4);
    } > APPLET_CODE

    .ARM.extab :
    {
        *(.ARM.extab*)
    } > APPLET_CODE

    .ARM.exidx :
    {
        *(.ARM.exidx*)
        . = ALIGN(4);
    } > APPLET_CODE

    __olearia_code_end = .;
    __olearia_data_load = .;

    .data : AT(__olearia_data_load)
    {
        . = ALIGN(4);
        __olearia_data_start = .;
        *(.data)
        *(.data*)
        . = ALIGN(4);
        __olearia_data_end = .;
    } > APPLET_DATA

    .bss (NOLOAD) :
    {
        . = ALIGN(4);
        __olearia_bss_start = .;
        *(.bss)
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        __olearia_bss_end = .;
    } > APPLET_DATA

    /DISCARD/ :
    {
        *(.ARM.attributes)
        *(.comment)
        *(.debug*)
    }
}
