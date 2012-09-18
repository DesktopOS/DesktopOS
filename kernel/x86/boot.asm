[BITS 32]

[global start]
[extern _ZN6Kernel12ArchSpecific5m_gdtE]
[extern _ZN6Kernel12ArchSpecific5m_tssE]
[extern _ZN6Kernel12ArchSpecific6m_gdtrE]
[extern _ZN6Kernel12ArchSpecific15m_kernelPageDirE]
start:
    ;; Store Multiboot magic number in edx for later use.
    mov edx, eax

    ;; Patch the address of the Task Segment Selector into the Global
    ;; Descriptor Table.
    mov eax, _ZN6Kernel12ArchSpecific5m_gdtE
    and eax, 0xFFFFFFF
    mov ecx, _ZN6Kernel12ArchSpecific5m_tssE
    and ecx, 0xFFFF
    shl ecx, 16
    or dword [eax+40], ecx
    mov ecx, _ZN6Kernel12ArchSpecific5m_tssE
    and ecx, 0xFF0000
    shr ecx, 16
    or dword [eax+44], ecx

    ;; Load the GDT.
    mov eax, _ZN6Kernel12ArchSpecific6m_gdtrE
    and eax, 0xFFFFFFF
    and dword [eax+2], 0xFFFFFFF
    lgdt [eax]

    mov eax, 16
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ;; Set up page directory table.
    mov eax, _ZN6Kernel12ArchSpecific15m_kernelPageDirE
    and eax, 0xFFFFFFF
    mov dword [eax], 0x183
    mov dword [eax+3072], 0x183

    ;; Enable paging.
    mov cr3, eax
    mov eax, cr4
    or eax, 0x10
    mov cr4, eax
    mov eax, cr0
    or eax, 0x80010000
    mov cr0, eax
    jmp 0x8:starthigh

[extern _ZN6Kernel4Boot14m_initialStackE]
[extern __bss_start]
[extern _end]
[extern _init]
[extern _ZN6Kernel4Boot7StartupEjP13multiboot_tag]
starthigh:
    ;; Reload the GDTR now that paging is enabled and the
    ;; GDT is in a different virtual location.
    mov eax, _ZN6Kernel12ArchSpecific6m_gdtrE
    or dword [eax+2], 0xC0000000
    lgdt [eax]

    ;; Set up an initial stack.
    mov eax, _ZN6Kernel4Boot14m_initialStackE
    mov esp, eax
    add esp, 0x1000
    mov ebp, eax

    ;; Load the Task Segment Selector. 0x28 is a pointer into the GDT.
    mov eax, 0x28
    ltr ax

    ;; Push parameters for startup function.
    or ebx, 0xC0000000
    push ebx
    push edx

    ;; Initialize the BSS section
    mov edi, __bss_start
    mov ecx, _end
    sub ecx, edi
    shr ecx, 2
    xor eax, eax
    cld
    rep stosd

    ;; Initialize exception handling and call global constructors.
    call _init

    ;; Call C++ startup function.
    call _ZN6Kernel4Boot7StartupEjP13multiboot_tag