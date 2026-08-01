.intel_syntax noprefix
.text
.code64

.global _ZN7desktop6kernel9ReadPort8Et
_ZN7desktop6kernel9ReadPort8Et:
    xor eax, eax
    mov edx, edi
    in al, dx
    ret

.global _ZN7desktop6kernel10ReadPort16Et
_ZN7desktop6kernel10ReadPort16Et:
    xor eax, eax
    mov edx, edi
    in ax, dx
    ret

.global _ZN7desktop6kernel10ReadPort32Et
_ZN7desktop6kernel10ReadPort32Et:
    mov edx, edi
    in eax, dx
    ret
    
.global _ZN7desktop6kernel10WritePort8Eth
_ZN7desktop6kernel10WritePort8Eth:
    mov edx, edi
    mov eax, esi
    out dx, al
    ret

.global _ZN7desktop6kernel11WritePort16Ett
_ZN7desktop6kernel11WritePort16Ett:
    mov edx, edi
    mov eax, esi
    out dx, ax
    ret

.global _ZN7desktop6kernel11WritePort32Etj
_ZN7desktop6kernel11WritePort32Etj:
    mov edx, edi
    mov eax, esi
    out dx, eax
    ret

.global _ZN7desktop4port4WaitEv
_ZN7desktop4port4WaitEv:
    jmp IoWait1
IoWait1:
    jmp IoWait2
IoWait2:
    ret