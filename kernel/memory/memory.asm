%define PGE 0x80

[global _ZN4Muon6Kernel13InvalidateTlbEPvS1_]
_ZN4Muon6Kernel13InvalidateTlbEPvS1_:
    test rsi, rsi   ; check if process is null
    jnz .hasProcess
    test rdi, rdi   ; check if address is null
    jnz .hasAddress
    mov rax, cr4    ; no process specified, so perform a full TLB flush
    and rax, ~PGE   ; clear page global extensions
    mov cr4, rax    ; and store in cr4
    or rax, PGE     ; now enable PGE again
    mov cr4, rax    ; and the TLB is fully flushed
    ret

.hasProcess:
    test rdi, rdi   ; check if address is null
    jnz .hasAddress
    mov rax, cr3    ; reload cr3
    mov cr3, rax    ; the non-global pages are now flushed
    ret

.hasAddress:
    invlpg [rdi]    ; invalidate page
    ret

[global _ZN4Muon6Kernel16SwitchPageTablesEm]
_ZN4Muon6Kernel16SwitchPageTablesEm:
    mov rax, rdi    ; load page table root physical address
    mov cr3, rax    ; load cr3
    ret
