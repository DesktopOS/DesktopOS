/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Process object
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ps;

extern Object* obRoot;
extern Queue* psRunQueue[32];

Process::Process(char* path, char** args, bool wait, Priority priority)
{
	type = PROCESS;
	threads = new TreeIterator(this);
	handles = new LinkedList();
	pageTables = new LinkedList();
	memoryMap = new LinkedList();
	system = false;
	elfInfo = 0;
	memoryInUse = 0;
	this->priority = priority;
	time = 0;
	char* arg0 = new char[Runtime::StringLength(path) + 1];
	Runtime::CopyString(arg0, path);
	if (args != 0)
	{
		this->args = new char*[256];
		this->args[0] = arg0;
		int x = 0;
		char* arg1;
		while (args[x])
		{
			arg1 = new char[Runtime::StringLength(args[x]) + 1];
			Runtime::CopyString(arg1, args[x]);
			this->args[x+1] = arg1;
			x++;
		}
		this->args[x+1] = 0;
	}
	else
	{
		char** arg = new char*[2];
		arg[0] = arg0;
		//Debug(arg[0]);
		//Debug("arg", (unsigned)arg);
		//Debug("arg[]", (unsigned)arg[0]);
		arg[1] = 0;
		this->args = arg;
	}
	this->wait = true;
	Runtime::CopyString(image, path);
	Runtime::CopyString(name, "/System/Processes/Temporary");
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
		memoryInUse = 0x800000;
		system = true;
		Runtime::CopyString(currentDir, "/");
		new Thread(&IdleLoop, this, false, THREAD_IDLE);
	}
	else
	{
		char num[32];
		Runtime::ToString(id, num);
		Runtime::CopyString(name, num);
		file = Ob::Open(image);
		if (!file)
			return FILE_NOT_FOUND;
		parentProcess = GetCurrentProcess();
		Runtime::CopyString(currentDir, "/Floppy Disk/Desktop");
		file->GetName(processName);
		imageContent = (unsigned char*)Memory::Allocate(file->GetSize());
		file->Read(imageContent);
		ElfHeader* elf = (ElfHeader*)imageContent;

		unsigned pd = (unsigned)Memory::Allocate(4096, true);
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

int Process::GetArguments(char* arg[])
{
	int i = 0;
	while (args[i])
		i++;
	//Debug(args[0]);
	arg = args;
	return i;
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

unsigned Process::GetMemoryUsage()
{
	return memoryInUse;
}

void Process::GetWorkingDirectory(char* path)
{
	Runtime::CopyString(path, currentDir);
}
