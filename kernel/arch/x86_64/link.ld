/* Script for -z combreloc: combine and sort reloc sections */
OUTPUT_FORMAT("elf64-x86-64", "elf64-x86-64",
        "elf64-x86-64")
OUTPUT_ARCH(i386:x86-64)
ENTRY(start)
kernel_mapping_addr = 0xffffffff80000000;
physical_load_addr = 0x00100000;
virtual_load_addr = kernel_mapping_addr + physical_load_addr;

PHDRS
{
      rodata PT_LOAD FILEHDR PHDRS FLAGS(4);
      text   PT_LOAD FLAGS(5);
      data   PT_LOAD FLAGS(6);
      /* Needed because an explicit PHDRS list synthesises nothing, and
         llvm-libc's thread locals give the image STT_TLS symbols that need a
         segment.  */
      tls    PT_TLS FLAGS(4);
      eh_frame_hdr 0x6474e550 FLAGS(4);
}

SECTIONS
{
  PROVIDE (__kernel_mapping_start = kernel_mapping_addr);
  PROVIDE (__executable_start = virtual_load_addr);

  /* The rodata phdr carries FILEHDR and PHDRS, so the headers occupy the front
     of the segment and .rodata begins directly after them.

     The load address is the section's address minus the mapping, not
     physical_load_addr plus SIZEOF_HEADERS: the section's alignment rounds the
     location counter up, and p_paddr is derived from the segment start, so
     using SIZEOF_HEADERS twice would leave p_paddr a few bytes below the page
     boundary, which markKernelPages() rejects.  */
  . = virtual_load_addr + SIZEOF_HEADERS;

  /* Read-only data */
  .rodata         : AT(ADDR(.rodata) - kernel_mapping_addr)
    {
      *(.rodata .rodata.* .gnu.linkonce.r.*)
    } : rodata
  .interp         : { *(.interp) }
  .note.gnu.build-id : { *(.note.gnu.build-id) }
  .rela.dyn       :
    {
      *(.rela.init)
      *(.rela.text .rela.text.* .rela.gnu.linkonce.t.*)
      *(.rela.fini)
      *(.rela.rodata .rela.rodata.* .rela.gnu.linkonce.r.*)
      *(.rela.data .rela.data.* .rela.gnu.linkonce.d.*)
      *(.rela.tdata .rela.tdata.* .rela.gnu.linkonce.td.*)
      *(.rela.tbss .rela.tbss.* .rela.gnu.linkonce.tb.*)
      *(.rela.ctors)
      *(.rela.dtors)
      *(.rela.got)
      *(.rela.bss .rela.bss.* .rela.gnu.linkonce.b.*)
      *(.rela.ldata .rela.ldata.* .rela.gnu.linkonce.l.*)
      *(.rela.lbss .rela.lbss.* .rela.gnu.linkonce.lb.*)
      *(.rela.lrodata .rela.lrodata.* .rela.gnu.linkonce.lr.*)
      *(.rela.ifunc)
    }
  .rela.plt       :
    {
      *(.rela.plt)
      PROVIDE_HIDDEN (__rela_iplt_start = .);
      *(.rela.iplt)
      PROVIDE_HIDDEN (__rela_iplt_end = .);
    }
  .rodata1        : { *(.rodata1) }
  .preinit_array     :
  {
    PROVIDE_HIDDEN (__preinit_array_start = .);
    KEEP (*(.preinit_array))
    PROVIDE_HIDDEN (__preinit_array_end = .);
  }
  .eh_frame_hdr : { *(.eh_frame_hdr) } : rodata : eh_frame_hdr
  .eh_frame       : ONLY_IF_RO { KEEP (*(.eh_frame)) } : rodata
  .gcc_except_table   : ONLY_IF_RO { *(.gcc_except_table .gcc_except_table.*) } : rodata

  /* Large-model read-only data (-mcmodel=large).  The stock GNU script puts
     this between .data and .bss, which only works because it lets ld
     synthesise segments.  Here it is assigned to the `rodata` phdr, so placing
     it there would stretch that PT_LOAD over the whole image, overlapping
     `text` and `data`.

     No address expression either: the stock script starts this section at the
     next page plus the current offset so a synthesised segment starts on a
     page boundary, which gains nothing for a section in an existing phdr and
     could leave it misaligned for its 16-byte-aligned contents.  */
  .lrodata :
  {
    *(.lrodata .lrodata.* .gnu.linkonce.lr.*)
  } : rodata

  /* Code */
  . = ALIGN(4096);
  .init           :
  {
    KEEP (*(SORT_NONE(.init)))
  } : text
  .plt            : { *(.plt) *(.iplt) } : text
  .text           :
  {
    *(.text.unlikely .text.*_unlikely .text.unlikely.*)
    *(.text.exit .text.exit.*)
    *(.text.startup .text.startup.*)
    *(.text.hot .text.hot.*)
    *(.text .stub .text.* .gnu.linkonce.t.*)
    /* -mcmodel=large puts code in .ltext (one section per function with
       -ffunction-sections).  Placed explicitly, since orphan handling could put
       it with read-only data in a non-executable segment.  */
    *(.ltext .ltext.*)
    /* .gnu.warning sections are handled specially by elf32.em.  */
    *(.gnu.warning)
  } : text
  .fini           :
  {
    KEEP (*(SORT_NONE(.fini)))
  }
  PROVIDE (__etext = .);
  PROVIDE (_etext = .);
  PROVIDE (etext = .);
  
  /* Data */
  . = ALIGN(4096);
  . = DATA_SEGMENT_ALIGN(4096, 4096);
  .eh_frame       : ONLY_IF_RW { KEEP (*(.eh_frame)) }: data
  .gcc_except_table   : ONLY_IF_RW { *(.gcc_except_table .gcc_except_table.*) } : data
  .exception_ranges   : ONLY_IF_RW { *(.exception_ranges .exception_ranges*) } : data

  .got.plt        : { *(.got.plt)  *(.igot.plt) } : data
  .got            : { *(.got) *(.igot) }  : data
  .data.rel.ro : { *(.data.rel.ro.local* .gnu.linkonce.d.rel.ro.local.*) *(.data.rel.ro* .gnu.linkonce.d.rel.ro.*) } : data

  
  /* Thread Local Storage sections  */
  .tdata    : { *(.tdata .tdata.* .gnu.linkonce.td.*) } : data : tls
  .tbss     : { *(.tbss .tbss.* .gnu.linkonce.tb.*) *(.tcommon) } : data : tls
  .init_array     :
  {
    PROVIDE_HIDDEN (__init_array_start = .);
    KEEP (*(SORT(.init_array.*)))
    KEEP (*(.init_array ))
    /* gcc uses crtbegin.o to find the start of
       the constructors, so we make sure it is
       first.  Because this is a wildcard, it
       doesn't matter if the user does not
       actually link against crtbegin.o; the
       linker won't look for a file to match a
       wildcard.  The wildcard also means that it
       doesn't matter which directory crtbegin.o
       is in.  */
    KEEP (*crtbegin.o(.ctors))
    KEEP (*crtbegin?.o(.ctors))
    /* We don't want to include the .ctor section from
       the crtend.o file until after the sorted ctors.
       The .ctor section from the crtend file contains the
       end of ctors marker and it must be last */
    KEEP (*(EXCLUDE_FILE (*crtend.o *crtend?.o ) .ctors))
    KEEP (*(SORT(.ctors.*)))
    KEEP (*(.ctors))
    PROVIDE_HIDDEN (__init_array_end = .);
  }
  .fini_array     :
  {
    PROVIDE_HIDDEN (__fini_array_start = .);
    KEEP (*crtbegin.o(.dtors))
    KEEP (*crtbegin?.o(.dtors))
    KEEP (*(EXCLUDE_FILE (*crtend.o *crtend?.o ) .dtors))
    KEEP (*(SORT(.dtors.*)))
    KEEP (*(.dtors))
    KEEP (*(SORT(.fini_array.*)))
    KEEP (*(.fini_array ))
    PROVIDE_HIDDEN (__fini_array_end = .);
  }
  .jcr            : { KEEP (*(.jcr)) } : data
  . = DATA_SEGMENT_RELRO_END (24, .);
  .data           :
  {
    *(.data .data.* .gnu.linkonce.d.*)
    SORT(CONSTRUCTORS)
  } : data
  
  .data1          : { *(.data1) }
  _edata = .;
  PROVIDE (edata = .);
  . = ALIGN(64 / 8);
  /* Pinned to the `data` phdr, so no address expression: see .lrodata above.  */
  .ldata :
  {
    *(.ldata .ldata.* .gnu.linkonce.l.*)
    . = ALIGN(. != 0 ? 64 / 8 : 1);
  } : data
  . = ALIGN(64 / 8);
  .bss            :
  {
    PROVIDE (__bss_start = .);
    *(.dynbss)
    *(.bss .bss.* .gnu.linkonce.b.*)
    *(COMMON)
    /* Align here to ensure that the .bss section occupies space up to
       _end.  Align after .bss to ensure correct alignment even if the
       .bss section disappears because there are no input sections.
       FIXME: Why do we need it? When there is no .bss section, we don't
       pad the .data section.  */
   . = ALIGN(. != 0 ? 64 / 8 : 1);
  } : data
  .lbss   :
  {
    *(.dynlbss)
    *(.lbss .lbss.* .gnu.linkonce.lb.*)
    *(LARGE_COMMON)
  }
  _end = .; PROVIDE (end = .);
  . = DATA_SEGMENT_END (.);
  
  
  /* Stabs debugging sections.  */
  .stab          0 : { *(.stab) }
  .stabstr       0 : { *(.stabstr) }
  .stab.excl     0 : { *(.stab.excl) }
  .stab.exclstr  0 : { *(.stab.exclstr) }
  .stab.index    0 : { *(.stab.index) }
  .stab.indexstr 0 : { *(.stab.indexstr) }
  /* DWARF debug sections.
     Symbols in the DWARF debugging sections are relative to the beginning
     of the section so we begin them at 0.  */
  /* DWARF 1 */
  .debug          0 : { *(.debug) }
  .line           0 : { *(.line) }
  /* GNU DWARF 1 extensions */
  .debug_srcinfo  0 : { *(.debug_srcinfo) }
  .debug_sfnames  0 : { *(.debug_sfnames) }
  /* DWARF 1.1 and DWARF 2 */
  .debug_aranges  0 : { *(.debug_aranges) }
  .debug_pubnames 0 : { *(.debug_pubnames) }
  /* DWARF 2 */
  .debug_info     0 : { *(.debug_info .gnu.linkonce.wi.*) }
  .debug_abbrev   0 : { *(.debug_abbrev) }
  .debug_line     0 : { *(.debug_line) }
  .debug_frame    0 : { *(.debug_frame) }
  .debug_str      0 : { *(.debug_str) }
  .debug_loc      0 : { *(.debug_loc) }
  .debug_macinfo  0 : { *(.debug_macinfo) }
  /* SGI/MIPS DWARF 2 extensions */
  .debug_weaknames 0 : { *(.debug_weaknames) }
  .debug_funcnames 0 : { *(.debug_funcnames) }
  .debug_typenames 0 : { *(.debug_typenames) }
  .debug_varnames  0 : { *(.debug_varnames) }
  /* DWARF 3 */
  .debug_pubtypes 0 : { *(.debug_pubtypes) }
  .debug_ranges   0 : { *(.debug_ranges) }
  .gnu.attributes 0 : { KEEP (*(.gnu.attributes)) }
  /DISCARD/ : { *(.comment) *(.note.GNU-stack) *(.gnu_debuglink) *(.gnu.lto_*) }
}