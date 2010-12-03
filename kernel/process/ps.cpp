/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Process manager
* Desktop Core Component
****************************************/

#include <exceptions.h>
#include <io.h>
#include <kernel.h>
#include <memory.h>
#include <object.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;

unsigned psNextHandle;
extern bool psHasFirstTaskRun;
Process* psSystemProcess;


void Kernel::CrashProcess(Process* ps, const char* message, unsigned param)
{
	unsigned* esp;
	__asm__ __volatile__ ("mov %%esp, %0": "=r"(esp));
	char buf[32];
	Device* console = (Device*)Open("/System/Devices/Console");
	
	console->Control(CONSOLE_SET_COLOR, BrightWhite);
	console->Control(CONSOLE_SET_BACKGROUND_COLOR, Red);
	console->Write("\n****************************************\n");
	console->Write("**  Exception in process ");
	console->Write(ps->processName);
	console->Write("\n");
	console->Write(message);
	
	if (param)
	{
		ToString(param, buf, 16);
		console->Write(" (");
		console->Write(buf);
		console->Write(")");
	}
	
	console->Write("\n\nStack backtrace:\n-----------------");
	for (int i=0; i<16; i++)
	{
		ToString(esp[i], buf, 16, 8);
		console->Write("\n ");
		console->Write(buf);
	}
	
	console->Write("\n****************************************\n\n\n");
	console->Control(CONSOLE_SET_COLOR, White);
	console->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
	ps->Terminate();
}

Process* Kernel::CreateProcess(const std::string& name, int flags, const char** args, Priority priority)
{
	return new Process(name.c_str(), flags, args, priority);
}

Thread* Kernel::CreateThread(void(*address)(), int flags, Process* ps, ThreadPriority priority, void (*userAddress)())
{
	return new Thread(address, ps, flags, priority, userAddress);
}

unsigned Kernel::GetAbsoluteThreadPriority(unsigned handle)
{
	Thread* t;
	if ((t = (Thread*)GetObjectFromHandle(handle)) && t->type == THREAD)
		return t->GetAbsolutePriority();
	return 0;
}

bool Kernel::GetEventStatus(unsigned handle)
{
	Event* e;
	if ((e = (Event*)GetObjectFromHandle(handle)) && e->type == EVENT)
		return e->GetStatus();
	return false;
}

unsigned Kernel::GetMemoryUsage(unsigned handle)
{
	Process* p;
	if ((p = (Process*)GetObjectFromHandle(handle)) && p->type == PROCESS)
		return p->GetMemoryUsage();
	return 0;
}

unsigned Kernel::GetThreadPriority(unsigned handle)
{
	Thread* t;
	if ((t = (Thread*)GetObjectFromHandle(handle)) && t->type == THREAD)
		return t->GetPriority();
	return 0;
}

unsigned Kernel::GetThreadProcessingTime(unsigned handle)
{
	Thread* t;
	if ((t = (Thread*)GetObjectFromHandle(handle)) && t->type == THREAD)
		return t->GetProcessingTime();
	return 0;
}

unsigned Kernel::GetPriority(unsigned handle)
{
	Process* p;
	if ((p = (Process*)GetObjectFromHandle(handle)) && p->type == PROCESS)
		return p->GetPriority();
	return 0;
}

unsigned Kernel::GetProcessingTime(unsigned handle)
{
	Process* p;
	if ((p = (Process*)GetObjectFromHandle(handle)) && p->type == PROCESS)
		return p->GetProcessingTime();
	return 0;
}

Process* Kernel::GetSystemProcess()
{
	return psSystemProcess;
}

Status Kernel::TerminateProcess(unsigned handle)
{
	Process* p;
	if ((p = (Process*)GetObjectFromHandle(handle)) && p->type == PROCESS)
		return p->Terminate();
	return STATUS_INVALID_HANDLE;
}

int Kernel::GetArguments(unsigned handle, char* args[])
{
	Process* p;
	if ((p = (Process*)GetObjectFromHandle(handle)) && p->type == PROCESS)
	{
		char** arg = 0;
		int num = p->GetArguments(arg);
		arg = p->args;
		char* buf = (char*)AllocateUserVirtualMemory();

		int x = 0;
		int i = 0;
		for (i=0; i<num; i++)
		{
			CopyString(buf + x, arg[i], 4096-x);
			args[i] = buf + x;
			x += StringLength(arg[i]) + 1;
		}
		args[++i] = 0;
		return num;
	}
	return STATUS_INVALID_HANDLE;
}

unsigned Kernel::GetCurrentProcessHandle()
{
	return ObCreateFileFromObject(GetCurrentProcess());
}

Status Kernel::GetError()
{
	if (psHasFirstTaskRun)
		return GetCurrentThread()->error;
	else
		return STATUS_OK;
}

void Kernel::GetProcessName(unsigned handle, char* name)
{
	Process* p;
	if ((p = (Process*)GetObjectFromHandle(handle)) && p->type == PROCESS)
	{
		p->GetProcessName(name);
		return;
	}
}

void Kernel::GetWorkingDirectory(unsigned handle, char* name)
{
	Process* p;
	if ((p = (Process*)GetObjectFromHandle(handle)) && p->type == PROCESS)
	{
		p->GetWorkingDirectory(name);
		return;
	}
}

unsigned Kernel::GetParentProcess(unsigned handle)
{
	Process* p;
	if ((p = (Process*)GetObjectFromHandle(handle)) && p->type == PROCESS)
	{
		return ObCreateFileFromObject(p->GetParentProcess());
	}
	return 0;
}

void Kernel::PulseEvent(unsigned handle)
{
	Event* e;
	if ((e = (Event*)GetObjectFromHandle(handle)) && e->type == EVENT)
		e->Pulse();
}

void Kernel::ResumeThread(unsigned handle)
{
	Thread* t;
	if ((t = (Thread*)GetObjectFromHandle(handle)) && t->type == THREAD)
		t->Resume();
}

void Kernel::SetError(Status status)
{
	if (psHasFirstTaskRun)
		GetCurrentThread()->error = status;
}

void Kernel::SetEventStatus(unsigned handle, bool status)
{
	Event* e;
	if ((e = (Event*)GetObjectFromHandle(handle)) && e->type == EVENT)
		e->SetStatus(status);
}

void Kernel::SetThreadPriority(unsigned handle, ThreadPriority priority)
{
	Thread* t;
	if ((t = (Thread*)GetObjectFromHandle(handle)) && t->type == THREAD)
		t->SetPriority(priority);
}

void Kernel::SetPriority(unsigned handle, Priority priority)
{
	Process* p;
	if ((p = (Process*)GetObjectFromHandle(handle)) && p->type == PROCESS)
		p->SetPriority(priority);
}

void Kernel::SuspendThread(unsigned handle)
{
	Thread* t;
	if ((t = (Thread*)GetObjectFromHandle(handle)) && t->type == THREAD)
		t->Suspend();
}
