OUTPUT_ARCH("riscv")

ENTRY(_start)

MEMORY
{
    tmem (rwxai) : ORIGIN = 0x81004000, LENGTH = 2032K
}

SECTIONS
{
    .text : {
        KEEP(*(.text))
    } >tmem

    .rodata : {
        KEEP(*(.rodata))
    } >tmem

    . = ALIGN(8);
    _edata = .;
}
