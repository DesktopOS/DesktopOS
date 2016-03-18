.intel_syntax noprefix

.extern _init
.extern _ZN4Muon6Kernel4Boot12InitialStackE
.extern _ZN4Muon6Kernel6GdtBspE
.extern _ZN4Muon6Kernel4Boot7StartupEjPK13multiboot_tag
.global starthigh
starthigh:
.cfi_startproc
    # Save multiboot magic number
    mov r12d, ebp

    # Disable the PIC
    mov al, 0xff
    out 0xa1, al
    out 0x21, al

    # Initialize stack
    lea rsp, _ZN4Muon6Kernel4Boot12InitialStackE
    add rsp, 0x2ff0
.cfi_def_cfa rsp, 8
    mov rbp, rsp

    # Reload GDT at high address
    lea rax, _ZN4Muon6Kernel4Boot11GdtRegisterE
    lea rdi, _ZN4Muon6Kernel6GdtBspE
    mov qword ptr [rax+2], rdi
    lgdt [rax]

    # Load the TSS
    mov ax, 16
    ltr ax

    # SS must be initialized to a null descriptor
    xor ax, ax
    mov ss, ax

    # Initialize exception handling and call global constructors.
    call _init

    # Call C++ startup function.
    mov edi, r12d
    mov esi, ebx
    mov rax, 0xffffffff80000000
    or rsi, rax
    call _ZN4Muon6Kernel4Boot7StartupEjPK13multiboot_tag
.cfi_endproc
