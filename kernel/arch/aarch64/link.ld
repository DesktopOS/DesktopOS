/* Linker script for the aarch64 kernel.  The x86-64 one is beside it, in
   kernel/arch/x86_64/link.ld, and the two are deliberately similar: the
   virtual layout is identical, so that every constant in
   kernel/include/kernel/memory.h means the same thing on both.

   kernel_mapping_addr is the same 0xffffffff80000000 the PC uses.  With a
   48-bit VA and a 4 KB granule that is TTBR1 level 0 slot 511, level 1 slot
   510, as on x86-64.  Nothing in kernel/memory/ has to know which architecture
   it is running on.

   The image is linked there, which is where it runs with aslr=0. Boot usually
   runs it elsewhere and relocates it there (kernel/layout.md), so nothing may
   take an address in the image as a constant: code reaches it PC-relative, and
   the symbols below are defined relative to sections so that they move with
   it.  */

OUTPUT_FORMAT("elf64-littleaarch64")
OUTPUT_ARCH(aarch64)

kernel_mapping_addr = 0xffffffff80000000;

/* RAM on the virt board starts at 0x40000000, and QEMU can place the
   devicetree there, padded to a full megabyte, so the kernel is loaded clear
   of 0x40000000-0x40100000.  tools/mkarm64image.py puts the boot header at
   0x40100000.

   0x40200000 rather than 0x40100000 also leaves room if QEMU ever pads the
   blob further, and 2 MB is the alignment the arm64 boot protocol asks for.  */
physical_load_addr = 0x40200000;
virtual_load_addr = kernel_mapping_addr + physical_load_addr;

/* The boot image places each PT_LOAD at its p_paddr and enters e_entry with
   the MMU off, so the ELF entry must be a physical address while every segment
   stays in the high half.  Deriving it from _start keeps the two in step.

   Giving the startup code its own low-addressed segment would not work:
   kernel/memory/init.cpp maps every PT_LOAD at its p_vaddr, so the kernel would
   map one of its own segments into the user half.  */
_start_physical = _start - kernel_mapping_addr;
ENTRY(_start_physical)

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

  /* The ELF header, which starts the image, and the base virtualAddressToPhysical subtracts:
     kernel_mapping_addr at the link address, plus the slide wherever boot moves the image. Both are
     relative to the header, which lld names __ehdr_start, rather than absolute, so they move with
     it. Not ADDR(.rodata) - SIZEOF_HEADERS: .rodata's alignment can leave a gap after the headers.  */
  __executable_start = __ehdr_start;
  __kernel_mapping_start = __ehdr_start - physical_load_addr;

  .interp         : { *(.interp) }
  .note.gnu.build-id : { *(.note.gnu.build-id) }

  /* What -pie makes for a dynamic linker. The kernel has none and reads none of it, except the
     relocations, which kernel/kernel/layout.cpp finds by the symbols around them.  */
  .hash           : { *(.hash) }
  .gnu.hash       : { *(.gnu.hash) }
  .dynsym         : { *(.dynsym) }
  .dynstr         : { *(.dynstr) }
  .relr.dyn       : ALIGN(8)
    {
      __relr_start = .;
      *(.relr.dyn)
      __relr_end = .;
    }
  .rela.dyn       : ALIGN(8)
    {
      __rela_start = .;
      *(.rela.dyn)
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
      *(.rela.ifunc)
      __rela_end = .;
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

  .dynamic        : { *(.dynamic) } : data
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
    KEEP (*crtbegin.o(.ctors))
    KEEP (*crtbegin?.o(.ctors))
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
  .bss            :
  {
    PROVIDE (__bss_start = .);
    *(.dynbss)
    *(.bss .bss.* .gnu.linkonce.b.*)
    *(COMMON)
    /* Align here to ensure that the .bss section occupies space up to
       _end.  Align after .bss to ensure correct alignment even if the
       .bss section disappears because there are no input sections.  */
   . = ALIGN(. != 0 ? 64 / 8 : 1);
  } : data
  _end = .; PROVIDE (end = .);
  . = DATA_SEGMENT_END (.);

  /* start.S zeroes .bss before anything has a stack, at the physical address,
     and does it eight bytes at a time -- hence the count in words rather than
     the size in bytes.  The ALIGN above is what makes the division exact.  */
  __bss_words = (_end - __bss_start) / 8;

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
