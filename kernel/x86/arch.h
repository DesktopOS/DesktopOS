/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Architecture-specific support (x86)
*   Desktop Kernel Core Component
**********************************************************/
#pragma once

struct TSS
{
	unsigned short backlink, __blh;
	unsigned esp0;
	unsigned short ss0, __ss0h;
	unsigned esp1;
	unsigned short ss1, __ss1h;
	unsigned esp2;
	unsigned short ss2, __ss2h;
	unsigned cr3;
	unsigned eip;
	unsigned eflags;
	unsigned eax, ecx, edx, ebx;
	unsigned esp, ebp, esi, edi;
	unsigned short es, __esh;
	unsigned short cs, __csh;
	unsigned short ss, __ssh;
	unsigned short ds, __dsh;
	unsigned short fs, __fsh;
	unsigned short gs, __gsh;
	unsigned short ldt, __ldth;
	unsigned short trace, bitmap;
};

class ArchSpecific
{
public:
    static void Initialize();

    static TSS* tss;
};