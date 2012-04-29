/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
*
* Process object
* Desktop Core Component
****************************************/

#include <debug.h>
#include <io.h>
#include <kernel.h>
#include <list>
#include <malloc.h>
#include <memory.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;
using namespace std;

extern InitializationState  keInitState;
extern Object* obRoot;
extern Queue* psRunQueue[32];
extern unsigned obNextId;
extern Process* psSystemProcess;

Process::Process(const std::string& path, unsigned flags, std::vector<std::string>& args, ProcessPriority::Enum priority)
    : Object(CreateFlags::Directory | CreateFlags::NotPersistent)
{
    if (keInitState < PHASE_4_SCHEDULER)
    {
        // The System process has not yet been created. Create it now.
    }

	Reference();
	//threads = new TreeIterator(this);
	memoryLock = CreateSemaphore();
	system = false;
	memoryInUse = 0;
	imageContent = 0;
	this->priority = priority;
	time = 0;
	/*unsigned length = StringLength(path) + 1;
	char* arg0 = new char[length];
	CopyString(arg0, path, length);
	if (args != 0)
	{
		this->args = new char*[256];
		this->args[0] = arg0;
		int x = 0;
		char* arg1;
		while (args[x])
		{
			length = StringLength(args[x]) + 1;
			arg1 = new char[length];
			CopyString(arg1, args[x], length);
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
	CopyString(image, path, 1024);
	CopyString(name, "/System/Processes/", 1024);

	Object* dir = Open("/System/Processes/System");
	if (!dir)
	{
		ConcatenateString(name, "System", 1024);
		DbgPrintf("Preparing to Create()");
		Status create = Create();
		if (create != STATUS_OK)
		{
			SetError(create);
			delete this;
			return;
		}
		CopyString(processName, "System", 1024);
		pageDirectory = (unsigned*)0xC0110000;
		physPagedir = (unsigned*)0x110000;
		parentProcess = 0;
		memoryInUse = 0x800000;
		system = true;
		CopyString(currentDir, "/", 1024);
		psSystemProcess = this;
		CreateThread(&IdleLoop, DONT_OPEN, this, THREAD_IDLE);
	}
	else
	{
		char num[32];
		id = obNextId++;
		ToString(id, num);
		ConcatenateString(name, num, 1024);
		Status create = Create();
		if (create != STATUS_OK)
		{
			SetError(create);
			delete this;
			return;
		}
		file = Open(image);
		if (!file)
		{
			throw NotFoundException();
			delete this;
			return;
		}
		parentProcess = GetCurrentProcess();
		CopyString(currentDir, parentProcess->currentDir, 1024);
		file->GetName(processName);

		unsigned pd = (unsigned)memalign(0x1000, 0x1000);
		pageDirectory = (unsigned*)pd;
		physPagedir = (unsigned*)VirtualToPhysical(pageDirectory);
		unsigned* systemPagedir = (unsigned*)0xC0110000;
		for (int i=0; i<768; i++)
			pageDirectory[i] = 0;
		for (int i=768; i<1024; i++)
			pageDirectory[i] = systemPagedir[i];
		handles[0] = new File(Open("/System/Devices/Keyboard"), FILE_READ, 0, 0);
		handles[1] = new File(Open("/System/Devices/Console"), FILE_WRITE, 0, 1);
		handles[2] = new File(Open("/System/Devices/Console"), FILE_WRITE, 0, 2);

		CreateThread(0, DONT_OPEN, this);
	}

	if (GetError() != STATUS_OK)
	{
		delete this;
		return;
	}

	if (flags & WAIT)
		Wait();*/
}

Process::~Process()
{
}

Status Process::Delete()
{
	/*Status err = Object::Delete();
	if (err == STATUS_OK)
		return STATUS_OK;
	else
		return err;*/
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
	CopyString(name, processName, 256);
}

bool Process::IsSystem()
{
	return system;
}

void Process::SetPriority(ProcessPriority::Enum priority)
{
	DisabledInterruptsRegion dir;
	/*unsigned oldPri = this->priority;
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
	}*/
	this->priority = priority;
}

Status Process::Terminate()
{
	//DisabledInterruptsRegion dir;
	threads->Reset();
	Thread* t;
	ObRemoveThreadWaitForObject(this);
	while ((t = (Thread*)threads->GetNextChild()))
	{
		t->Terminate();
	}

	//Delete();

	map<int, File*>::iterator itr;
	for (itr = handles.begin(); itr != handles.end(); ++itr)
	{
		itr->second->Close();
	}

	if (GetCurrentProcess() == this)
	{
		Close();
		Yield();
	}
	else
	{
		Close();
	}
	return STATUS_OK;
}

unsigned Process::GetMemoryUsage()
{
	return memoryInUse;
}

void Process::GetWorkingDirectory(char* path)
{
	CopyString(path, currentDir, 1024);
}
