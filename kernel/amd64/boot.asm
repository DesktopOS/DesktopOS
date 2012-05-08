[BITS 64]
[global start]
[extern startup]
[extern _init]
[extern tss]
[extern __bss_start]
[extern _end]

start:
  ;; Create Global Descriptor Table
  mov eax, 0x100000
  mov dword [eax], 0
  mov dword [eax+4], 0
  mov dword [eax+8], 0xFFFF
  mov dword [eax+12], 0xCF9A00
  mov dword [eax+16], 0xFFFF
  mov dword [eax+20], 0xCF9200
  mov dword [eax+24], 0xFFFF
  mov dword [eax+28], 0xCFFA00
  mov dword [eax+32], 0xFFFF
  mov dword [eax+36], 0xCFF200
  mov dword [eax+40], 0x10000068
  mov dword [eax+44], 0xC0808911

  mov eax, 0x110000
  mov word [eax], 0xFFFF
  mov dword [eax+2], 0x100000
  lgdt [eax]

  mov dword [eax], 0x183
  mov dword [eax+4], 0
  mov dword [eax+3072], 0x183

  mov eax, 16
  mov ds,ax
  mov es,ax
  mov fs,ax
  mov gs,ax
  mov ss,ax

  mov eax, 0x110000
  mov cr3, eax
  mov eax, cr4
  or eax, 0x10
  mov cr4, eax
  mov eax, cr0
  or eax, 0x80010000
  mov cr0, eax
  jmp 0x8:starthigh

starthigh:
  mov eax, 0xC010F000
  mov word [eax], 0xFFFF
  mov dword [eax+2], 0xC0100000
  lgdt [eax]
  mov esp, 0xC0112000
  mov ebp, esp
  mov eax, 0x28
  ltr ax
  add ebx, 0xC0000000
  push ebx

  ;; Initialize the BSS section
  mov edi, __bss_start
  mov ecx, _end
  sub ecx, edi
  shr ecx, 2
  xor eax, eax
  cld
  rep stosd

  call _init
  call startup

MULTIBOOT2_HEADER_MAGIC     equ 0xE85250D6
MULTIBOOT_ARCHITECTURE_I386 equ 0
MULTIBOOT_HEADER_FLAGS equ MULTIBOOT_PAGE_ALIGN | MULTIBOOT_MEMORY_INFO
CHECKSUM equ -(MULTIBOOT_HEADER_MAGIC + MULTIBOOT_HEADER_FLAGS)

align 8
multiboot_header_begin:
  dd MULTIBOOT2_HEADER_MAGIC
  dd MULTIBOOT_ARCHITECTURE_I386
  dd multiboot_header_end - multiboot_header_begin
  dd -(MULTIBOOT2_HEADER_MAGIC + MULTIBOOT_ARCHITECTURE_I386 + (multiboot_header_end - multiboot_header_begin)
  dd
multiboot_header_end: