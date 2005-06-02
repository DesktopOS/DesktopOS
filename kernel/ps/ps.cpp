/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Process manager
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ps;

unsigned psNextHandle;
extern bool psHasFirstTaskRun;

ObjectHandle::ObjectHandle(Object* object)
{
	handle = psNextHandle++;
	this->object = object;
	iterator = 0;
}

void Ps::Crash(Process* ps, char* message, unsigned param)
{
	Console* console = (Console*)Ob::Open("/Devices/Console");
	console->SetColor(BrightWhite);
	console->Write("\n****************************************\n");
	console->Write("**  Exception in process ");
	console->Write(ps->processName);
	console->Write("\n**  ----------------------------------\n** ");
	console->Write(message);
	if (param)
	{
		char buf[32];
		Runtime::ToString(param, buf, 16);
		console->Write(" (");
		console->Write(buf);
		console->Write(")");
	}
	console->Write("\n****************************************\n\n\n");
	ps->Terminate();
}

unsigned Ps::GetAbsoluteThreadPriority(unsigned handle)
{
	Thread* t;
	if ((t = (Thread*)Ob::GetObjectFromHandle(handle)) && t->type == THREAD)
		return t->GetAbsolutePriority();
	return 0;
}

unsigned Ps::GetThreadPriority(unsigned handle)
{
	Thread* t;
	if ((t = (Thread*)Ob::GetObjectFromHandle(handle)) && t->type == THREAD)
		return t->GetPriority();
	return 0;
}

unsigned Ps::GetThreadProcessingTime(unsigned handle)
{
	Thread* t;
	if ((t = (Thread*)Ob::GetObjectFromHandle(handle)) && t->type == THREAD)
		return t->GetProcessingTime();
	return 0;
}

unsigned Ps::GetPriority(unsigned handle)
{
	Process* p;
	if ((p = (Process*)Ob::GetObjectFromHandle(handle)) && p->type == PROCESS)
		return p->GetPriority();
	return 0;
}

unsigned Ps::GetProcessingTime(unsigned handle)
{
	Process* p;
	if ((p = (Process*)Ob::GetObjectFromHandle(handle)) && p->type == PROCESS)
		return p->GetProcessingTime();
	return 0;
}

Status Ps::TerminateProcess(unsigned handle)
{
	Process* p;
	if ((p = (Process*)Ob::GetObjectFromHandle(handle)) && p->type == PROCESS)
		return p->Terminate();
	return INVALID_HANDLE;
}

void Ps::GetArguments(char* args)
{
	Runtime::CopyString(args, Ps::GetCurrentProcess()->args);
}

unsigned Ps::GetCurrentProcessHandle()
{
	ObjectHandle* h = new ObjectHandle(GetCurrentProcess());
	GetCurrentProcess()->handles->AddItem(h);
	return h->handle;
}

Status Ps::GetError()
{
	if (psHasFirstTaskRun)
		return GetCurrentThread()->error;
	else
		return OK;
}

void Ps::GetProcessName(unsigned handle, char* name)
{
	Process* p;
	if ((p = (Process*)Ob::GetObjectFromHandle(handle)) && p->type == PROCESS)
	{
		p->GetProcessName(name);
		return;
	}
}

void Ps::GetWorkingDirectory(unsigned handle, char* name)
{
	Process* p;
	if ((p = (Process*)Ob::GetObjectFromHandle(handle)) && p->type == PROCESS)
	{
		p->GetWorkingDirectory(name);
		return;
	}
}

unsigned Ps::GetParentProcess(unsigned handle)
{
	Process* p;
	if ((p = (Process*)Ob::GetObjectFromHandle(handle)) && p->type == PROCESS)
	{
		ObjectHandle* h = new ObjectHandle(p->GetParentProcess());
		GetCurrentProcess()->handles->AddItem(h);
		return h->handle;
	}
	return 0;
}

Status Ps::LoadLibrary(char* name)
{
	char debug[32];
	Object* c = Ob::Open("/Devices/Console");
	c->Write(name);
	File* file = (File*)Ob::Open(name);
	while (1);
	if (!file)
	{
		Panic("FNF");
		return FILE_NOT_FOUND;
	}
	c->Write("File loaded\n");

	unsigned char* img = (unsigned char*)Memory::Allocate(file->GetSize());
	file->Read(img);
	ElfHeader* elf = (ElfHeader*)img;
	ElfSegment* seg;
	ElfDynamic* dyn;
	if (elf->magic[0] != 0x7F || elf->magic[1] != 'E' || elf->magic[2] != 'L' || elf->magic[3] != 'F')
		return INVALID_IMAGE;
	if (elf->bitness != 1 || elf->endian != 1 || elf->ver_1 != 1 || elf->file_type != 3 || elf->machine != 3 || elf->ver_2 != 1)
		return INVALID_IMAGE;
	img += elf->phtab_offset;
	unsigned char* origImg = img;
	c->Write("Image loaded\n");

	unsigned rel = 0, relTotalSize = 0, relEntrySize = 0;

	for (int i = 0; i < elf->num_phs; i++)
	{
		seg = (ElfSegment*)(img + elf->phtab_ent_size * i);
		if (seg->type == 2)			// DYNAMIC
		{
			c->Write("DYNAMIC segment\n");
			unsigned offset = seg->offset;
			Queue libs;
			unsigned strOffset = 0;
			Item* lib;
			char loadPath[256];
			while (dyn = (ElfDynamic*)(origImg + offset))
			{
				if (dyn->type == 0) // NULL
					break;
				if (dyn->type == 1)	// NEEDED
					libs.Enqueue(new Item(dyn->ptr));
				if (dyn->type == 17) // REL
				{
					rel = dyn->ptr;
					c->Write("REL: ");
					Runtime::ToString(dyn->ptr, debug, 16);
					c->Write(debug);
					c->Write("\n");
				}
				if (dyn->type == 18) // RELSZ
				{
					relTotalSize = dyn->ptr;
					c->Write("RELSZ: ");
					Runtime::ToString(dyn->ptr, debug, 16);
					c->Write(debug);
					c->Write("\n");
				}
				if (dyn->type == 19) // RELENT
				{
					relEntrySize = dyn->ptr;
					c->Write("RELENT: ");
					Runtime::ToString(dyn->ptr, debug, 16);
					c->Write(debug);
					c->Write("\n");
				}
				if (dyn->type == 5)	// STRTAB
					strOffset = dyn->ptr;
				offset += 8;
			}
			
			if (!strOffset && !libs.IsEmpty())
				EndThread();
			while (!libs.IsEmpty())
			{
				lib = (Item*)libs.Dequeue();
				Runtime::CopyString(loadPath, "/FileSystem/Desktop/Library/");
				Runtime::ConcatenateString(loadPath, (char*)(strOffset + lib->value + 3));
				loadPath[Runtime::StringLength(loadPath)-3] = 0;
				if (LoadLibrary(loadPath) != OK)
					EndThread();
			}

			if (rel && relTotalSize && relEntrySize)
			{
				for (ElfRelocation* r = (ElfRelocation*)(rel + origImg); r < (ElfRelocation*)(rel + origImg + relTotalSize); r += relEntrySize)
				{
					Runtime::ToString(r->info, debug, 16);
					c->Write(debug);
					c->Write("       ");
					Runtime::ToString(r->offset, debug, 16);
					c->Write(debug);
					c->Write("\n");
				}
			}
		}
		else if(seg->type == 1)		// LOAD
		{
			c->Write("LOAD segment\n");
			unsigned char* chr;
			if (!(chr = (unsigned char*)Memory::AllocateVirtualMemory(seg->mem_size)))
				return OUT_OF_MEMORY;
			file->Read(chr, seg->offset, seg->disk_size);
		}
	}
	c->Write("Library loaded\n");
	return OK;
}

void Ps::ResumeThread(unsigned handle)
{
	Thread* t;
	if ((t = (Thread*)Ob::GetObjectFromHandle(handle)) && t->type == THREAD)
		t->Resume();
}

void Ps::SetError(Status status)
{
	if (psHasFirstTaskRun)
		GetCurrentThread()->error = status;
}

void Ps::SetThreadPriority(unsigned handle, ThreadPriority priority)
{
	Thread* t;
	if ((t = (Thread*)Ob::GetObjectFromHandle(handle)) && t->type == THREAD)
		t->SetPriority(priority);
}

void Ps::SetPriority(unsigned handle, Priority priority)
{
	Process* p;
	if ((p = (Process*)Ob::GetObjectFromHandle(handle)) && p->type == PROCESS)
		p->SetPriority(priority);
}

void Ps::SuspendThread(unsigned handle)
{
	Thread* t;
	if ((t = (Thread*)Ob::GetObjectFromHandle(handle)) && t->type == THREAD)
		t->Suspend();
}
