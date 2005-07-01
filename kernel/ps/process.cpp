/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Process object
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ps;

extern Object* obRoot;
extern Queue* psRunQueue[32];

Process::Process(char* path, char* args, bool wait, Priority priority)
{
	type = PROCESS;
	threads = new TreeIterator(this);
	handles = new LinkedList();
	pageTables = new LinkedList();
	memoryMap = new LinkedList();
	system = false;
	this->priority = priority;
	time = 0;
	if (args != 0)
		Runtime::CopyString(this->args, args);
	else
		this->args[0] = 0;
	this->wait = true;
	Runtime::CopyString(image, path);
	Runtime::CopyString(name, "/Processes/Temporary");
	SetError(Create());
	if (GetError() != OK)
		return;
	if (wait)
		Wait();
}

Status Process::Create()
{
	Object::Create();
	memoryMap->AddItem(new MemoryRange(0, 0x1000, 0xBFFFFFFF));
	Object* dir = (Object*)GetParent();
	if (!dir->GetChild()->GetSibling())
	{
		Runtime::CopyString(name, "System");
		Runtime::CopyString(processName, "System");
		pageDirectory = (unsigned*)0xC0110000;
		physPagedir = (unsigned*)0x110000;
		parentProcess = 0;
		system = true;
		Runtime::CopyString(currentDir, "/");
		new Thread(&IdleLoop, this, false, THREAD_IDLE);
	}
	else
	{
		char num[32];
		Runtime::ToString(id, num);
		Runtime::CopyString(name, num);
		//Object* c = Ob::Open("/Devices/Console");
		//c->Write(GetCurrentProcess()->currentDir);
		file = Ob::Open(image);
		if (!file)
			return FILE_NOT_FOUND;
		parentProcess = GetCurrentProcess();
		Runtime::CopyString(currentDir, "/FileSystem/Desktop");
		file->GetName(processName);
		unsigned* size;
		file->GetAttribute("Size", size);
		unsigned char* img = (unsigned char*)Memory::Allocate(*size);
		file->Read(img);
		ElfHeader* elf = (ElfHeader*)img;

		unsigned pd = (unsigned)Memory::Allocate(8192);
		pd += 4096;
		pd &= 0xFFFFF000;
		pageDirectory = (unsigned*)pd;
		physPagedir = (unsigned*)Memory::VirtualToPhysical(pageDirectory);
		unsigned* systemPagedir = (unsigned*)0xC0110000;
		for (int i=0; i<768; i++)
			pageDirectory[i] = 0;
		for (int i=768; i<1024; i++)
			pageDirectory[i] = systemPagedir[i];
		new Thread(elf->entry, this);
	}
	return OK;
}

Status Process::Delete()
{
	Status err = Object::Delete();
	if (err == OK)
	{
		delete threads;
		delete handles;
		delete pageTables;
		return OK;
	}
	else
		return err;
}

Process* Process::GetParentProcess()
{
	return parentProcess;
}

unsigned Process::GetPriority()
{
	return (unsigned)priority;
}

unsigned Process::GetProcessingTime()
{
	return time * 10;
}

void Process::GetProcessName(char* name)
{
	Runtime::CopyString(name, processName);
}

bool Process::IsSystem()
{
	return system;
}

void Process::SetPriority(Priority priority)
{
	Io::DisableInterrupts();
	unsigned oldPri = this->priority;
	threads->Reset();
	Thread* t;
	while (t = (Thread*)threads->GetNextChild())
	{
		if (t->state == RUN || t->state == SLEEP)
		{
			this->priority = (Priority)oldPri;
			psRunQueue[t->GetAbsolutePriority()]->FindAndDequeue(t);
			this->priority = priority;
			psRunQueue[t->GetAbsolutePriority()]->Enqueue(t);
		}
	}
	this->priority = priority;
	Io::EnableInterrupts();
}

Status Process::Terminate()
{
	Io::DisableInterrupts();
	threads->Reset();
	Thread* t;
	RemoveThreadWaitForObject(this);
	while (t = (Thread*)threads->GetNextChild())
	{
		t->state == TERMINATE;
		psRunQueue[t->GetAbsolutePriority()]->FindAndDequeue(t);
		t->Delete();
		delete t;
	}
	
	Delete();
	Io::EnableInterrupts();
	if (GetCurrentProcess() == this)
		Yield();
	return OK;
}

void Process::GetWorkingDirectory(char* path)
{
	Runtime::CopyString(path, currentDir);
}
