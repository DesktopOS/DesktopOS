OUTPUT_FORMAT("elf32-i386")
ENTRY(start)
virt = 0xC0000000; /* 3 gig */
phys = 0x100000; /* 1 meg */
SECTIONS
{
	.text virt : AT(phys)
	{
		code = .;
            	*(.text)
	        . = ALIGN(4096);
	}
	
	.data : AT(phys + (data - code))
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
		. = ALIGN(4096);
	}
	
	.bss : AT(phys + (bss - code))
	{
		bss = .;
		*(.bss)
		*(COMMON)
		. = ALIGN(4096);
	}
	
	end = .;
}
