[BITS 32]
[global start]
[extern main]
[extern ExInitialize]
[extern _atexit]
[extern InitPDE]

start:
  mov esp, 0x00200000
  push ebx
  ;mov eax, 0x100000
  ;mov dword [eax], 0x183
  ;mov dword [eax+3072], 0x183
  ;mov dword [eax+3068], 0x183
  ;mov dword [eax+3076], 0x183
  ;mov eax, 0x100000
  ;mov cr3, eax
  ;mov eax, cr0
  ;or eax, 0x80000000
  ;mov cr0, eax
  ;add esp, 0xC0000000
  call ExInitialize
  call main
  call _atexit
  cli
  hlt

MULTIBOOT_PAGE_ALIGN   equ 1<<0
MULTIBOOT_MEMORY_INFO  equ 1<<1

MULTIBOOT_HEADER_MAGIC equ 0x1BADB002
MULTIBOOT_HEADER_FLAGS equ MULTIBOOT_PAGE_ALIGN | MULTIBOOT_MEMORY_INFO
CHECKSUM equ -(MULTIBOOT_HEADER_MAGIC + MULTIBOOT_HEADER_FLAGS)

align 4
dd MULTIBOOT_HEADER_MAGIC
dd MULTIBOOT_HEADER_FLAGS
dd CHECKSUM