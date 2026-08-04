.intel_syntax noprefix

# Used to convert virtual addresses to physical
#define OFFSET 0xffffffff80000000

# CR4 flags
#define PSE 0x10
#define PAE 0x20
#define PGE 0x80
#define OSFXSR 0x200
#define OSXMMEXCPT 0x400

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
#define PG 0x80000000

# PTE flags
#define P 0x1
#define RW 0x2
#define G 0x100

.extern __bss_start
.extern _end
.extern _ZN7desktop6kernel4boot11GdtRegisterE
.extern _ZN7desktop6kernel4boot9Identity3E
.extern _ZN7desktop6kernel4boot8Initial4E
.extern _ZN7desktop6kernel6GdtBspE
.extern _ZN7desktop6kernel10DirectMap3E
.extern _ZN7desktop6kernel6TssBspE

.code32
.global start32
start32:
    # Preserve multiboot magic number
    mov ebp, eax

    # N.B. ebx contains the physcal address of the multiboot information structure

    # Clear BSS (includes page tables)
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
    or dword ptr [edx+0x20], ecx                       # TSS descriptor
    mov ecx, offset _ZN7desktop6kernel6TssBspE - OFFSET # load physical address of TSS
    shr ecx, 16
    and ecx, 0xff
    or dword ptr [edx+0x24], ecx
    mov ecx, offset _ZN7desktop6kernel6TssBspE - OFFSET # load physical address of TSS
    and ecx, 0xff000000
    or dword ptr [edx+0x24], ecx

    # Load the GDT
    mov eax, offset _ZN7desktop6kernel4boot11GdtRegisterE - OFFSET # load physical address of GDTR
    mov dword ptr [eax+2], edx                                    # physical address of GDT
    lgdt [eax]                                                    # limit is already set in GDTR

    # Enable FXSAVE, SIMD exceptions, global pages, PAE, and large pages.
    #
    # OSXMMEXCPT is what routes an unmasked SIMD floating point exception to vector 0x13, where the
    # handler for it is. Without it the processor raises an invalid opcode exception instead, which
    # names the instruction rather than what was wrong with its operands.
    mov eax, cr4
    or eax, OSFXSR | OSXMMEXCPT | PGE | PAE | PSE
    mov cr4, eax

    # Direct map PDPT. Only its address is needed: the entries are written by
    # initializeDirectMap once the memory map says how much RAM to cover.
    mov esi, offset _ZN7desktop6kernel10DirectMap3E - OFFSET    # load physical address of PDPT

    # Identity mapping PDPT. Its two entries are compile-time constants and are
    # built in memory/init.cpp, so only its address is needed here.
    mov edx, offset _ZN7desktop6kernel4boot9Identity3E - OFFSET # load physical address of PDPT

    # Initialize initial PML4
    mov eax, offset _ZN7desktop6kernel4boot8Initial4E - OFFSET  # load physical address of PML4
    or edx, G | RW | P                                          # set attributes for identity PDPT
    mov dword ptr [eax], edx                                    # set PML4E to point to identity PDPT
    mov dword ptr [eax+0x800], eax                              # set PML4E to point to PML
    or dword ptr [eax+0x800], G | RW | P                        # set attributes for PML4
    or esi, G | RW | P                                          # set attributes for direct map PDPT
    mov dword ptr [eax+0xff0], esi                              # set PML4E to point to direct map PDPT
    mov dword ptr [eax+0xff8], edx                              # set PML4E to point to identity PDPT

    # Load page directory
    mov cr3, eax

    # Enable long mode, syscalls, and no-execute
    mov ecx, IA32_EFER
    rdmsr
    or eax, NXE | LME | SCE # write to low dword of MSR value
    wrmsr

    # Enable paging, alignment, write-protect, and numeric exceptions
    mov eax, cr0
    or eax, PG | MA | WP | NE
    mov cr0, eax

    # Jump to 64-bit code segment
.att_syntax
    ljmpl $8, $(start64 - OFFSET)
.intel_syntax noprefix

.code64
.extern starthigh
start64:
    movabs rdx, offset starthigh - OFFSET
    mov rax, OFFSET
    or rax, rdx
    jmp rax
