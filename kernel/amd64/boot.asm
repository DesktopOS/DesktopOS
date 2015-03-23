[bits 32]

;; Used to convert virtual addresses to physical
%define OFFSET 0xffffffff80000000

;; CR4 flags
%define PSE 0x10
%define PAE 0x20
%define PGE 0x80
%define OSFXSR 0x200

;; EFER flags
%define IA32_EFER 0xc0000080
%define SCE 0x1
%define LME 0x100
%define NXE 0x800

;; CR0 flags
%define PE 0x1
%define NE 0x20
%define MA 0x40000
%define WP 0x10000
%define PG 0x80000000

[extern __bss_start]
[extern _end]
[extern _ZN6Kernel12ArchSpecific5m_gdtE]
[extern _ZN6Kernel12ArchSpecific13m_gdtRegisterE]
[extern _ZN6Kernel12ArchSpecific12m_kernelPdptE]
[extern _ZN6Kernel12ArchSpecific12m_kernelPml4E]
[extern _ZN6Kernel12ArchSpecific5m_tssE]
[global start32]
start32:
    ;; Preserve multiboot magic number
    mov ebp, eax

    ;; N.B. ebx contains the physcal address of the multiboot information structure

    ;; Clear BSS (includes page tables and GDT)
    mov edi, (__bss_start - OFFSET) ; load physical address of .bss
    mov ecx, (_end - OFFSET)        ; load physical address of end of .bss
    sub ecx, edi                    ; size of .bss
    shr ecx, 2                      ; number of dwords to clear
    xor eax, eax                    ; initialize with 0
    cld
    rep stosd

    ;; Initialize the GDT
    mov edx, (_ZN6Kernel12ArchSpecific5m_gdtE - OFFSET) ; load physical address of GDT
    mov dword [edx+12], 0x00209B00                      ; kernel 64-bit code
    mov ecx, (_ZN6Kernel12ArchSpecific5m_tssE - OFFSET) ; load physical address of TSS
    shl ecx, 16                                         ; low word is stored in upper half of dword
    mov dword [edx+16], ecx                             ; TSS descriptor
    or dword [edx+16], 0x67                             ; TSS segment limit
    mov dword [edx+20], 0x8000e900                      ; TSS descriptor
    mov dword [edx+24], 0xffffffff                      ; upper half of base address

    ;; Load the GDT
    mov eax, (_ZN6Kernel12ArchSpecific13m_gdtRegisterE - OFFSET)    ; load physical address of GDTR
    mov dword [eax+2], edx                                          ; physical address of GDT
    lgdt [eax]                                                      ; limit is already set in GDTR

    ;; Enable FXSAVE, global pages, PAE, and large pages
    mov eax, cr4
    or eax, OSFXSR | PGE | PAE | PSE
    mov cr4, eax

    ;; Initialize PDPT
    mov edx, (_ZN6Kernel12ArchSpecific12m_kernelPdptE - OFFSET) ; load physical address of PDPT
    mov dword [edx], 0x183                                      ; 1 GB page
    mov dword [edx+0xff0], 0x183                                ; 1 GB page

    ;; Initialize PML4
    mov eax, (_ZN6Kernel12ArchSpecific12m_kernelPml4E - OFFSET) ; load physical address of PML4
    or edx, 3                                                   ; present and writable
    mov dword [eax], edx                                        ; point to PDPT
    mov dword [eax+0xff0], eax                                  ; selfmap
    or dword [eax+0xff0], 3                                     ; present and writable
    mov dword [eax+0xff8], edx                                  ; point to PDPT

    ;; Load page directory
    mov cr3, eax

    ;; Enable long mode, syscalls, and no-execute
    mov ecx, IA32_EFER
    rdmsr
    or eax, NXE | LME | SCE ; write to low dword of MSR value
    wrmsr

    ;; Enable paging, alignment, write-protect, and numeric exceptions
    mov eax, cr0
    or eax, PG | MA | WP | NE
    mov cr0, eax

    ;; Jump to 64-bit code segment
    jmp dword 8:(start64 - OFFSET)

[bits 64]
start64:
    mov rdx, (starthigh - OFFSET)
    mov rax, OFFSET
    or rax, rdx
    jmp rax

[extern _init]
[extern _ZN6Kernel4Boot14m_initialStackE]
[extern _ZN6Kernel4Boot7StartupEjP13multiboot_tag]
starthigh:
    ;; Save multiboot magic number
    mov r12d, ebp

    ;; Initialize stack
    mov rsp, _ZN6Kernel4Boot14m_initialStackE
    add rsp, 0x2000
    mov rbp, rsp

    ;; Reload GDT at high address
    mov rax, _ZN6Kernel12ArchSpecific13m_gdtRegisterE
    mov qword [rax+2], _ZN6Kernel12ArchSpecific5m_gdtE
    lgdt [rax]

    ;; Load the TSS
    mov ax, 16
    ltr ax

    ;; Initialize exception handling and call global constructors.
    call _init

    ;; Call C++ startup function.
    mov edi, r12d
    mov esi, ebx
    mov rax, 0xffffffff80000000
    or rsi, rax
    call _ZN6Kernel4Boot7StartupEjP13multiboot_tag
