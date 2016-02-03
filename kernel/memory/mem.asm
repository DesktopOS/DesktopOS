%define PGE 0x80

[global _ZN6Kernel6Memory13InvalidateTLBEPNS_7ProcessEPv]
_ZN6Kernel6Memory13InvalidateTLBEPNS_7ProcessEPv:
    test rdi, rdi   ; check if process is null
    jnz .hasProcess
    mov rax, cr4    ; no process specified, so perform a full TLB flush
    and rax, ~PGE   ; clear page global extensions
    mov cr4, rax    ; and store in cr4
    or rax, PGE     ; now enable PGE again
    mov cr4, rax    ; and the TLB is fully flushed
    ret

.hasProcess:
    test rsi, rsi   ; check if address is null
    jnz .hasAddress
    mov rax, cr3    ; reload cr3
    mov cr3, rax    ; the non-global pages are now flushed
    ret

.hasAddress:
    invlpg [rsi]    ; invalidate page
    ret
