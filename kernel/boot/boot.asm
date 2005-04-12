[BITS 32]
[global start]
[extern main]
[extern _main]
[extern tss]

start:
  mov eax, 0x400000
  mov dword [eax], 0x183
  mov dword [eax+3072], 0x183
  mov dword [eax+4092], 0x400183
  
  mov eax, 0x102000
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
  mov dword [eax+40], 0x21000068
  mov dword [eax+44], 0xC0808910
  
  mov eax, 0x101FFA
  mov word [eax], 48
  mov dword [eax+2], 0x102000
  lgdt [eax]
  
  mov eax, 16
  mov ds,ax
  mov es,ax
  mov fs,ax
  mov gs,ax
  mov ss,ax
  
  mov eax, 0x400000
  mov cr3, eax
  mov eax, cr4
  or eax, 0x10
  mov cr4, eax
  mov eax, cr0
  or eax, 0x80010000
  mov cr0, eax
  jmp 0x8:starthigh
  
starthigh:
  mov esp, 0xC0104000
  mov ebp, esp
  ;mov eax, 0x28
  ;ltr ax
  push ebx
  call _main
  call main

MULTIBOOT_PAGE_ALIGN   equ 1<<0
MULTIBOOT_MEMORY_INFO  equ 1<<1

MULTIBOOT_HEADER_MAGIC equ 0x1BADB002
MULTIBOOT_HEADER_FLAGS equ MULTIBOOT_PAGE_ALIGN | MULTIBOOT_MEMORY_INFO
CHECKSUM equ -(MULTIBOOT_HEADER_MAGIC + MULTIBOOT_HEADER_FLAGS)

align 4
dd MULTIBOOT_HEADER_MAGIC
dd MULTIBOOT_HEADER_FLAGS
dd CHECKSUM
