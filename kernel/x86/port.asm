[BITS 32]
[global _ZN6Kernel4Port5Read8Et]
_ZN6Kernel4Port5Read8Et:
	xor eax, eax
	mov edx, [esp+4]
	in al, dx
	retn

[global IoReadPort16]
IoReadPort16:
	xor eax, eax
	mov edx, [esp+4]
	in ax, dx
	retn
	
[global IoReadPort32]
IoReadPort32:
	xor eax, eax
	mov edx, [esp+4]
	in eax, dx
	retn
	
[global _ZN6Kernel4Port6Write8Eth]
_ZN6Kernel4Port6Write8Eth:
	mov edx, [esp+4]
	mov eax, [esp+8]
	out dx, al
	retn
	
[global IoWritePort16]
IoWritePort16:
	mov edx, [esp+4]
	mov eax, [esp+8]
	out dx, ax
	retn

[global IoWritePort32]
IoWritePort32:
	mov edx, [esp+4]
	mov eax, [esp+8]
	out dx, eax
	retn

[global _ZN6Kernel4Port4WaitEv]
_ZN6Kernel4Port4WaitEv:
	jmp IoWait1
IoWait1:
	jmp IoWait2
IoWait2:
	retn

[global user_resolve_symbol]
user_resolve_symbol:
	mov eax, 44
	mov edx, esp
	int 80
	add esp, 8
	jmp eax

[global read_cr0]
read_cr0:
	mov eax, cr0
	retn

[global write_cr0]
write_cr0:
	push ebp
	mov ebp, esp
	mov eax, [ebp+8]
	mov cr0,  eax
	pop ebp
	retn

[global read_cr2]
read_cr2:
	mov eax, cr2
	retn

[global read_cr3]
read_cr3:
	mov eax, cr3
	retn

[global write_cr3]
write_cr3:
	push ebp
	mov ebp, esp
	mov eax, [ebp+8]
	mov cr3, eax
	pop ebp
	retn

[global load_segments]
load_segments:
	push eax
	mov eax, 16
	mov ds, ax
	mov es, ax
	mov fs, ax
	mov gs, ax
	mov ss, ax
	jmp 8:load_cs
load_cs:
	pop eax
	retn

[global get_registers]
get_registers:
	push ebx
	mov ebx,[8+esp]
	mov [ebx], eax
	mov [ebx+4], ebx
	mov [ebx+8], ecx
	mov [ebx+12], edx
	mov [ebx+16], esi
	mov [ebx+20], edi
	mov [ebx+24], esp
	mov [ebx+28], ebp
	mov [ebx+32], eax
	mov [ebx+34], cs
	mov [ebx+36], ds
	mov [ebx+38], es
	mov [ebx+40], fs
	mov [ebx+42], gs
	mov [ebx+44], ss
	pop ebx
	retn
