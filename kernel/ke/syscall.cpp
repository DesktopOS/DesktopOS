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

unsigned SystemCall(int call, unsigned* param)
{
	Console* con = (Console*)Ob::Open("/Devices/Console");
	char buf[32];
	Process* ps = Ps::GetCurrentProcess();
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
				Runtime::ToString(param[0], buf);
				con->WriteLine(buf);
				Runtime::ToString(h->handle, buf);
				con->WriteLine(buf);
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
	}
}
