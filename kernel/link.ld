
OUTPUT_FORMAT("elf32-i386")
physical_load_addr = 0x00101000;
ENTRY(start)

SECTIONS
{
    . = physical_load_addr;

        .text :
	    {
	            *(.text)
		            *(.rodata)
			        }

				    .data ALIGN (0x1000) :
				        {
					                __CTOR_LIST__ = .; LONG((__CTOR_END__ - __CTOR_LIST__) / 4 - 2) *(.ctors)   LONG(0) __CTOR_END__ = .;
							                __DTOR_LIST__ = .; LONG((__DTOR_END__ - __DTOR_LIST__) / 4 - 2) *(.dtors) LONG(0) __DTOR_END__ = .;
									        *(.data)
										    }

										        .bss :
											    {
											            _sbss = .;
												            *(COMMON)
													            *(.bss)
														            _ebss = .;
															        }
																}

