.intel_syntax noprefix

#include <arch/xstate.inc>

# Used to convert virtual addresses to physical
#define OFFSET 0xffffffff80000000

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
.extern _ZN7desktop6kernel10DirectMap3E
.extern _ZN7desktop6kernel6TssBspE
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
    mov edi, offset __bss_start - OFFSET # load physical address of .bss
    mov ecx, offset _end - OFFSET        # load physical address of end of .bss
    sub ecx, edi                         # size of .bss
    shr ecx, 2                           # number of dwords to clear
    xor eax, eax                         # initialize with 0
    cld
    rep stosd

    # Initialize the GDT
    mov edx, offset _ZN7desktop6kernel6GdtBspE - OFFSET # load physical address of GDT
    mov ecx, offset _ZN7desktop6kernel6TssBspE - OFFSET # load physical address of TSS
    shl ecx, 16                                        # low word is stored in upper half of dword
    or dword ptr [rdx+0x20], ecx                       # TSS descriptor
    mov ecx, offset _ZN7desktop6kernel6TssBspE - OFFSET # load physical address of TSS
    shr ecx, 16
    and ecx, 0xff
    or dword ptr [rdx+0x24], ecx
    mov ecx, offset _ZN7desktop6kernel6TssBspE - OFFSET # load physical address of TSS
    and ecx, 0xff000000
    or dword ptr [rdx+0x24], ecx

    # Load the GDT. The register's base is 64 bits wide and its limit is already set, so the whole
    # base is written rather than its low half.
    mov eax, offset _ZN7desktop6kernel4boot11GdtRegisterE - OFFSET # physical address of GDTR
    mov qword ptr [rax+2], rdx                                    # physical address of GDT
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

    # Direct map PDPT. Only its address is needed: the entries are written by
    # initializeDirectMap once the memory map says how much RAM to cover.
    mov esi, offset _ZN7desktop6kernel10DirectMap3E - OFFSET    # load physical address of PDPT

    # Identity mapping PDPT. Its two entries are compile-time constants and are
    # built in memory/init.cpp, so only its address is needed here.
    mov edx, offset _ZN7desktop6kernel4boot9Identity3E - OFFSET # load physical address of PDPT

    # Initialize initial PML4. No global bit on any of these. It is meaningful only in an entry that
    # maps a page, and an entry naming another table is not one: Intel ignores it there, AMD requires
    # it to be zero and faults every translation through an entry that sets it -- on the instruction
    # after cr3 is loaded, with no interrupt table to say so.
    mov eax, offset _ZN7desktop6kernel4boot8Initial4E - OFFSET  # load physical address of PML4
    or edx, RW | P                                              # set attributes for identity PDPT
    mov dword ptr [rax], edx                                    # set PML4E to point to identity PDPT
    mov dword ptr [rax+0x800], eax                              # set PML4E to point to PML
    or dword ptr [rax+0x800], RW | P                            # set attributes for PML4
    or esi, RW | P                                              # set attributes for direct map PDPT
    mov dword ptr [rax+0xff0], esi                              # set PML4E to point to direct map PDPT
    mov dword ptr [rax+0xff8], edx                              # set PML4E to point to identity PDPT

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
    movabs rsp, offset _ZN7desktop6kernel4boot12InitialStackE
    add rsp, 0x2ff0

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

    # Reload the code segment out of the new GDT and enter the high half in one step: a far return
    # is the only way to write CS in long mode.
    movabs rax, offset starthigh
    push KCODE64
    push rax
.att_syntax
    lretq
.intel_syntax noprefix
