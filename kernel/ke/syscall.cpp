/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* System call
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

void* keSyscall[] = {
		0,
		0,
		(void*)Memory::AllocateVirtualPage,
		0,
		(void*)Ps::Sleep
};

unsigned SystemCall(int call, unsigned* param)
{
	unsigned ret;
	for (int i=7; i>=0; i--)
		__asm__ __volatile__ ("push %0": :"r"(param[i]));
	/*__asm__ __volatile__ ("call %1\n"
						  "mov %%eax, %0\n"
						  "add $32, %%esp": "=r"(ret) : "m"(keSyscall[call]));*/
	return ret;

	/*Process* ps = Ps::GetCurrentProcess();
	switch (call)
	{
	case OB_OPEN:
		{
			Object* o = Ob::Open((char*)param[0]);
			if (!o)
				return FILE_NOT_FOUND;
			ObjectHandle* h = new ObjectHandle(o);
			ps->handles->AddItem(h);
			return h->handle;
		}
	case MM_ALLOCATEVIRTUALPAGE:
		return (unsigned)Memory::AllocateVirtualPage(param[0], (Memory::Access)param[1]);
	case OB_CONSOLE_WRITELINE:
		{
			ObjectHandle* h;
			ps->handles->Reset();
			while (h = (ObjectHandle*)ps->handles->CurrentItem())
			{
				if (h->handle == param[0])
				{
					Console* c = (Console*)h->object;
					c->WriteLine((char*)param[1]);
					return Ok;
				}
				ps->handles->Next();
			}
			return INVALID_HANDLE;
		}
	default:
		return NOT_IMPLEMENTED;
	}*/
}
