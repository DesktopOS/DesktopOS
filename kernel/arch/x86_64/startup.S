.intel_syntax noprefix

#include <arch/xstate.inc>

#include <arch/asmoffsets.h>

# Page definitions
#define StartApCode 0x8000
#define StartApData 0x9000

# CR4 flags
#define PSE 0x10
#define PAE 0x20
#define PGE 0x80
#define OSFXSR 0x200
#define OSXMMEXCPT 0x400
#define OSXSAVE 0x40000

# EFER flags
#define IA32_EFER 0xc0000080
#define SCE 0x1
#define LME 0x100
#define NXE 0x800

# CR0 flags
#define PE 0x1
#define NE 0x20
#define MA 0x40000
#define WP 0x10000
#define NW 0x20000000
#define CD 0x40000000
#define PG 0x80000000

# Segments
#define KCODE64 8
#define KCODE32 0x18
#define KDATA 0x10
#define TSS 0x20

.extern _init
.extern _ZN7desktop6kernel4boot12InitialStackE
.extern _ZN7desktop6kernel6GdtBspE
.extern _ZN7desktop6kernel4boot7startupEPKNS1_8BootInfoE
.global starthigh
starthigh:
.cfi_startproc
    # Initialize segment descriptors
    mov ax, KDATA
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    # Disable the PIC
    mov al, 0xff
    out 0xa1, al
    out 0x21, al

    # Initialize stack
    lea rsp, _ZN7desktop6kernel4boot12InitialStackE
    add rsp, 0x2ff0
.cfi_def_cfa rsp, 8
    mov rbp, rsp
    fninit
    sub rsp, 16
    mov dword ptr [rsp], 0x1f80
    ldmxcsr [rsp]
    add rsp, 16

    # Reload GDT at high address
    lea rax, _ZN7desktop6kernel4boot11GdtRegisterE
    lea rdi, _ZN7desktop6kernel6GdtBspE
    mov qword ptr [rax+2], rdi
    lgdt [rax]

    # Load the TSS
    mov ax, TSS
    ltr ax

    # Point gs at the stand-in control block, which holds the protection level until
    # initializeProcessor publishes this processor's own; every lock reads and writes the level
    # there, and the heap takes one to allocate that block (kernel/interrupt-levels.md). After the
    # selector loads above, which zero the base.
    lea rax, _ZN7desktop6kernel17EarlyControlBlockE
    mov rdx, rax
    shr rdx, 32
    mov ecx, 0xc0000101
    wrmsr

    # Initialize exception handling and call global constructors
    call _init

    # Call C++ startup function. boot.S left the BootInfo's physical address in r12; the kernel
    # reads it through the alias of low memory at kernel_mapping_addr, which is why the loader
    # places the block in the first gigabyte.
    mov rdi, r12
    mov rax, 0xffffffff80000000
    or rdi, rax
    call _ZN7desktop6kernel4boot7startupEPKNS1_8BootInfoE
.cfi_endproc


.code16
.global StartAp16
.global StartApEnd
.set CR0MASK, ~(NW | CD | 0xc)
.set GDT, StartApData + SapGdt
.set GDTR, StartApData + SapGdtr
.set PAGEDIRECTORY, StartApData + SapPageDirectory
.set INITIALIZEPROCESSOR, StartApData + SapInitializeProcessor
.set START32, StartAp32 - StartAp16 + StartApCode
.set START64, StartAp64 - StartAp16 + StartApCode
StartAp16:
    # Disable the PIC and interrupts
    cli
    mov al, 0xff
    out 0xa1, al
    out 0x21, al

    # Load GDT
    xor ax, ax
    mov ds, ax

.att_syntax
    lgdt GDTR
.intel_syntax

    # Enable protection
    mov eax, cr0
    or eax, PE
    mov cr0, eax

.att_syntax
    ljmpl $KCODE32, $START32
.intel_syntax

.code32
StartAp32:
    # Initialize segment descriptors
    mov ax, KDATA
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    # Enable XSAVE, SIMD exceptions, global pages, PAE, and large pages. An application processor
    # has its own cr4 and gets the same value as the bootstrap one in boot.S, where the reason for
    # each bit is written down.
    require_v3
    mov eax, cr4
    or eax, OSXSAVE | OSFXSR | OSXMMEXCPT | PGE | PAE | PSE
    mov cr4, eax
    enable_xstate

    # Load page directory
    mov edx, PAGEDIRECTORY
    mov eax, dword ptr [edx]
    mov cr3, eax

    # Enable long mode, syscalls, and no-execute
    mov ecx, IA32_EFER
    rdmsr
    or eax, NXE | LME | SCE
    wrmsr

    # Enable protection, paging, alignment, write-protect, and numeric exceptions
    mov eax, cr0
    and eax, CR0MASK
    or eax, PE | PG | MA | WP | NE
    mov cr0, eax

.att_syntax
    jmp $KCODE64, $START64
.intel_syntax

.code64
StartAp64:
.cfi_startproc
    # Initialize stack
    lea rsp, _ZN7desktop6kernel4boot12InitialStackE
    add rsp, 0x2ff0
.cfi_def_cfa rsp, 8
    mov rbp, rsp
    fninit
    sub rsp, 16
    mov dword ptr [rsp], 0x1f80
    ldmxcsr [rsp]
    add rsp, 16

    # Reload GDT at high address
    mov rax, GDTR
    mov rsi, GDT
    mov rdi, qword ptr [rsi]
    mov qword ptr [rax+2], rdi
    lgdt [rax]

.att_syntax
    lgdt GDTR
.intel_syntax

    # Load the TSS
    mov ax, TSS
    ltr ax

    # Finish processor initialization
    mov rax, INITIALIZEPROCESSOR
    call [rax]

StartApEnd:
.cfi_endproc
