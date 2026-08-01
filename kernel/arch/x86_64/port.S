.intel_syntax noprefix
.text
.code64

.global _ZN7desktop6kernel9readPort8Et
_ZN7desktop6kernel9readPort8Et:
    xor eax, eax
    mov edx, edi
    in al, dx
    ret

.global _ZN7desktop6kernel10readPort16Et
_ZN7desktop6kernel10readPort16Et:
    xor eax, eax
    mov edx, edi
    in ax, dx
    ret

.global _ZN7desktop6kernel10readPort32Et
_ZN7desktop6kernel10readPort32Et:
    mov edx, edi
    in eax, dx
    ret
    
.global _ZN7desktop6kernel10writePort8Eth
_ZN7desktop6kernel10writePort8Eth:
    mov edx, edi
    mov eax, esi
    out dx, al
    ret

.global _ZN7desktop6kernel11writePort16Ett
_ZN7desktop6kernel11writePort16Ett:
    mov edx, edi
    mov eax, esi
    out dx, ax
    ret

.global _ZN7desktop6kernel11writePort32Etj
_ZN7desktop6kernel11writePort32Etj:
    mov edx, edi
    mov eax, esi
    out dx, eax
    ret

.global _ZN7desktop4port4waitEv
_ZN7desktop4port4waitEv:
    jmp IoWait1
IoWait1:
    jmp IoWait2
IoWait2:
    ret