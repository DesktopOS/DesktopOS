OUTPUT_FORMAT("elf32-i386")
physical_load_addr = 0x00200000;
virtual_load_addr = 0xC0200000;
ENTRY(start)

SECTIONS
{
    .text virtual_load_addr : AT(physical_load_addr)
    {
    	code = .;
	*(.text)
	*(.rodata)
    }

    .data ALIGN (0x1000) : AT(physical_load_addr + (data - code))
    {
    	data = .;
	__CTOR_LIST__ = .;
	LONG((__CTOR_END__ - __CTOR_LIST__) / 4 - 2)
	*(.ctors)
	LONG(0)
	__CTOR_END__ = .;
	__DTOR_LIST__ = .;
	LONG((__DTOR_END__ - __DTOR_LIST__) / 4 - 2)
	*(.dtors)
	LONG(0)
	__DTOR_END__ = .;
	*(.data)
    }

    .bss : AT(physical_load_addr + (bss - code))
    {
    	bss = .;
        _sbss = .;
        *(COMMON)
        *(.bss)
        _ebss = .;
    }
}

