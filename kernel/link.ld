OUTPUT_FORMAT("elf32-i386")
physical_load_addr = 0x00112000;
virtual_load_addr = 0xC0112000;
ENTRY(start)

SECTIONS
{
    .text virtual_load_addr : AT(physical_load_addr)
    {
    	code = .;
	*(.text)
	*(.text.*)
	*(.gnu.linkonce.*)
    }

    .data ALIGN (0x1000) : AT(physical_load_addr + (data - code))
    {
    	data = .;
	__CTOR_LIST__ = .;
	LONG((__CTOR_END__ - __CTOR_LIST__) / 4 - 2)
	*(.ctors)
	LONG(0)
	__CTOR_END__ = .;
	*(.data)
    }

   .rodata : AT(physical_load_addr + (rodata - code))
   {
	rodata = .;
	*(.rodata)
	*(.rodata.*)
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

