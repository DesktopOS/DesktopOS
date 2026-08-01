.intel_syntax noprefix
.text
.code64

.global _ZN7Desktop6Kernel9ReadPort8Et
_ZN7Desktop6Kernel9ReadPort8Et:
    xor eax, eax
    mov edx, edi
    in al, dx
    ret

.global _ZN7Desktop6Kernel10ReadPort16Et
_ZN7Desktop6Kernel10ReadPort16Et:
    xor eax, eax
    mov edx, edi
    in ax, dx
    ret

.global _ZN7Desktop6Kernel10ReadPort32Et
_ZN7Desktop6Kernel10ReadPort32Et:
    mov edx, edi
    in eax, dx
    ret
    
.global _ZN7Desktop6Kernel10WritePort8Eth
_ZN7Desktop6Kernel10WritePort8Eth:
    mov edx, edi
    mov eax, esi
    out dx, al
    ret

.global _ZN7Desktop6Kernel11WritePort16Ett
_ZN7Desktop6Kernel11WritePort16Ett:
    mov edx, edi
    mov eax, esi
    out dx, ax
    ret

.global _ZN7Desktop6Kernel11WritePort32Etj
_ZN7Desktop6Kernel11WritePort32Etj:
    mov edx, edi
    mov eax, esi
    out dx, eax
    ret

.global _ZN7Desktop4Port4WaitEv
_ZN7Desktop4Port4WaitEv:
    jmp IoWait1
IoWait1:
    jmp IoWait2
IoWait2:
    ret