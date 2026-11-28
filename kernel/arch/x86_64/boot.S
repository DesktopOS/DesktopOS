.intel_syntax noprefix

#include <arch/xstate.inc>

# Where the image is linked and the boot page tables map the first gigabyte of physical memory
# (kLinkMappingBase). This file runs at the image's physical address, through the firmware's identity
# map, so a RIP-relative address is a physical one, and adding this makes it the linked one.
#define LINK_MAPPING 0xffffffff80000000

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
#define NE 0x20
#define MA 0x40000
#define WP 0x10000

# PTE flags
#define P 0x1
#define RW 0x2
#define G 0x100

# Segments
#define KCODE64 8
#define KDATA 0x10

.extern __bss_start
.extern _end
.extern _ZN7desktop6kernel4boot11GdtRegisterE
.extern _ZN7desktop6kernel4boot12InitialStackE
.extern _ZN7desktop6kernel4boot9Identity3E
.extern _ZN7desktop6kernel4boot8Initial4E
.extern _ZN7desktop6kernel6GdtBspE
.extern starthigh

.code64
.global start
start:
    # The EFI loader in kernel/machine/pc/efi/ enters here with the machine already in long mode:
    # paging on over the firmware's identity map, interrupts masked, boot services gone, and the
    # physical address of the BootInfo in rdi. Everything below either replaces a piece of that
    # state with the kernel's own or adds what the firmware does not set.
    #
    # Nothing here may touch a firmware structure, and nothing may use the stack until the kernel
    # has one of its own: the stack this arrives on is the firmware's and is not reachable through
    # the page tables installed below. The BootInfo is kept in a register for the same reason, and
    # is not read until the kernel is running high.
    mov r12, rdi

    # Clear BSS, which is where the page tables and the initial stack both live
    lea rdi, [rip + __bss_start]
    lea rcx, [rip + _end]
    sub rcx, rdi                         # size of .bss
    shr rcx, 2                           # number of dwords to clear
    xor eax, eax                         # initialize with 0
    cld
    rep stosd

    # Load the GDT, at its physical address for now: starthigh loads it again where the image runs,
    # once it has filled in the TSS descriptor there. The register's base is 64 bits wide and its
    # limit is already set, so the whole base is written rather than its low half.
    lea rdx, [rip + _ZN7desktop6kernel6GdtBspE]
    lea rax, [rip + _ZN7desktop6kernel4boot11GdtRegisterE]
    mov qword ptr [rax+2], rdx
    lgdt [rax]

    # Data segments out of the new table, so that nothing below depends on a firmware descriptor.
    # The code segment cannot be reloaded this way and is left to the far return at the end.
    mov ax, KDATA
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    # Enable XSAVE, SIMD exceptions, global pages, PAE, and large pages. PAE is already on -- long
    # mode requires it -- and the rest the firmware is not obliged to have set.
    #
    # OSXMMEXCPT is what routes an unmasked SIMD floating point exception to vector 0x13, where the
    # handler for it is. Without it the processor raises an invalid opcode exception instead, which
    # names the instruction rather than what was wrong with its operands.
    require_v3
    mov rax, cr4
    or eax, OSXSAVE | OSFXSR | OSXMMEXCPT | PGE | PAE | PSE
    mov cr4, rax
    enable_xstate

    # The initial PML4: the first gigabyte identity mapped, where this runs, and at LINK_MAPPING,
    # where the image is linked; both through Identity3. placeKernel adds the rest once it has chosen
    # where everything goes (kernel/layout.md). No global bit on either: it is meaningful only in an
    # entry that maps a page, and an entry naming another table is not one: Intel ignores it there,
    # AMD requires it to be zero and faults every translation through an entry that sets it -- on the
    # instruction after cr3 is loaded, with no interrupt table to say so.
    lea rdx, [rip + _ZN7desktop6kernel4boot9Identity3E]
    lea rax, [rip + _ZN7desktop6kernel4boot8Initial4E]
    or rdx, RW | P
    mov qword ptr [rax], rdx                                    # slot 0: the identity map
    mov qword ptr [rax+0xff8], rdx                              # slot 511: the linked image

    # Load page directory. The kernel is executing inside the gigabyte the identity entry covers,
    # so the instruction after this one is still mapped.
    mov cr3, rax

    # Discard what the firmware's tables left behind. Loading cr3 keeps global entries, PGE was
    # raised a few instructions ago, and anything touched since -- the GDT, these tables -- may have
    # been cached from a firmware entry that set the global bit. Clearing PGE is what drops them.
    mov rcx, cr4
    mov rdx, rcx
    and edx, ~PGE
    mov cr4, rdx
    mov cr4, rcx

    # A stack of the kernel's own, at the alias of low memory rather than at its physical address:
    # the identity entry those tables carry is read only, and the far return at the end of this
    # needs somewhere it may push to. The firmware's stack is not reachable at all from here.
    lea rsp, [rip + _ZN7desktop6kernel4boot12InitialStackE + 0x2ff0]
    movabs rax, LINK_MAPPING
    add rsp, rax

    # Enable syscalls and no-execute. Long mode is already enabled; it is set here as well so that
    # the value written is the whole of what this kernel requires rather than a difference.
    mov ecx, IA32_EFER
    rdmsr
    or eax, NXE | LME | SCE # write to low dword of MSR value
    wrmsr

    # Enable alignment, write-protect, and numeric exceptions. Paging is already on.
    mov rax, cr0
    and eax, ~0xc # Clear EM and TS for eager extended-state switching.
    or eax, MA | WP | NE
    mov cr0, rax

    # Reload the code segment out of the new GDT and enter the image where it was linked in one
    # step: a far return is the only way to write CS in long mode.
    lea rax, [rip + starthigh]
    movabs rcx, LINK_MAPPING
    add rax, rcx
    push KCODE64
    push rax
.att_syntax
    lretq
.intel_syntax noprefix
