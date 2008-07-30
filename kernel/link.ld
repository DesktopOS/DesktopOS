OUTPUT_FORMAT("elf32-i386")
physical_load_addr = 0x00112000;
virtual_load_addr = 0xC0112000;
ENTRY(start)

SECTIONS
{
	.text virtual_load_addr : AT(physical_load_addr)
	{
		*(.text)
		*(.gnu.linkonce.*)
		*(.text.*)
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
	}
	
	.rodata :
	{
		*(.rodata)
		*(.rodata.*)
	}
	
	.data :
	{
		*(.data)
		*(.data.*)
	}
	
	.bss :
	{
		*(.bss)
		*(.bss.*)
		*(COMMON)
	}
}
