/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
* 
* Process object
* Desktop Core Component
****************************************/

#include <kernel.h>
#include <algorithm>
#include <list>
using namespace Kernel;
using namespace std;
using namespace Kernel::Ps;

extern Object* obRoot;
extern Queue* psRunQueue[32];
extern unsigned obNextId;

Process::Process(const char* path, char** args, bool wait, Priority priority)
: Object()
{
	type = PROCESS;
	//persistent = false;
	threads = new TreeIterator(this);
	memoryLock = new Mutex();
	system = false;
	elfInfo = 0;
	memoryInUse = 0;
	imageContent = 0;
	this->priority = priority;
	time = 0;
	unsigned length = RtlStringLength(path) + 1;
	char* arg0 = new char[length];
	RtlCopyString(arg0, path, length);
	if (args != 0)
	{
		this->args = new char*[256];
		this->args[0] = arg0;
		int x = 0;
		char* arg1;
		while (args[x])
		{
			length = RtlStringLength(args[x]) + 1;
			arg1 = new char[length];
			RtlCopyString(arg1, args[x], length);
			this->args[x+1] = arg1;
			x++;
		}
		this->args[x+1] = 0;
	}
	else
	{
		char** arg = new char*[2];
		arg[0] = arg0;
		arg[1] = 0;
		this->args = arg;
	}
	this->wait = true;
	RtlCopyString(image, path, 1024);
	RtlCopyString(name, "/System/Processes/", 1024);
	
	memoryMap.push_front(new MemoryRange(NONE, 0x1000, 0xBFFFFFFF));
	Object* dir = Ob::Open("/System/Processes/System", false);
	if (!dir)
	{
		RtlConcatenateString(name, "System", 1024);
		Status create = Create();
		if (create != OK)
		{
			Ps::SetError(create);
			delete this;
			return;
		}
		RtlCopyString(processName, "System", 1024);
		pageDirectory = (unsigned*)0xC0110000;
		physPagedir = (unsigned*)0x110000;
		parentProcess = 0;
		memoryInUse = 0x800000;
		system = true;
		RtlCopyString(currentDir, "/", 1024);
		new Thread(&IdleLoop, this, false, THREAD_IDLE);
	}
	else
	{
		char num[32];
		id = obNextId++;
		Runtime::ToString(id, num);
		RtlConcatenateString(name, num, 1024);
		Status create = Create();
		if (create != OK)
		{
			Ps::SetError(create);
			delete this;
			return;
		}
		file = Ob::Open(image);
		if (!file)
		{
			Ps::SetError(NOT_FOUND);
			delete this;
			return;
		}
		parentProcess = GetCurrentProcess();
		RtlCopyString(currentDir, parentProcess->currentDir, 1024);
		file->GetName(processName);
		imageContent = new char[file->GetSize()];
		file->Read(imageContent, file->GetSize());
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

	if (Ps::GetError() != OK)
	{
		delete this;
		return;
	}

	if (wait)
		Wait();
}

Process::~Process()
{
	delete threads;
	delete memoryLock;
	delete elfInfo;
	delete[] imageContent;
}

Status Process::Delete()
{
	Status err = Object::Delete();
	if (err == OK)
		return OK;
	else
		return err;
}

int Process::GetArguments(char* arg[])
{
	int i = 0;
	while (args[i])
		i++;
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
	RtlCopyString(name, processName, 256);
}

bool Process::IsSystem()
{
	return system;
}

void Process::SetPriority(Priority priority)
{
	IoDisableInterrupts();
	unsigned oldPri = this->priority;
	threads->Reset();
	Thread* t;
	while ((t = (Thread*)threads->GetNextChild()))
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
	IoEnableInterrupts();
}

Status Process::Terminate()
{
	IoDisableInterrupts();
	threads->Reset();
	Thread* t;
	ObRemoveThreadWaitForObject(this);
	while ((t = (Thread*)threads->GetNextChild()))
	{
		ObRemoveThreadWaitForObject(t);
		t->state = TERMINATE;
		psRunQueue[t->GetAbsolutePriority()]->FindAndDequeue(t);
		t->Delete();
		//delete t;
	}
	
	//Delete();
	
	list<ObjectHandle*>::iterator itr;
	for (itr = handles.begin(); itr != handles.end(); ++itr)
	{
		(*itr)->object->Close();
		delete *itr;
	}

	list<Mapping*>::iterator mapping;
	for (mapping = mappings.begin(); mapping != mappings.end(); ++mapping)
	{
		Mapping* map = *mapping;
		mappings.erase(*mapping);
	}
	
	list<PTE*>::iterator pte;
	for (pte = pageTables.begin(); pte != pageTables.end(); ++pte)
	{
	}

	if (GetCurrentProcess() == this)
		Yield();
	IoEnableInterrupts();
	return OK;
}

unsigned Process::GetMemoryUsage()
{
	return memoryInUse;
}

void Process::GetWorkingDirectory(char* path)
{
	RtlCopyString(path, currentDir, 1024);
}
