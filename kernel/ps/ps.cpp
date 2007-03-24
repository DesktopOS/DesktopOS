/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2007 Andrew Harper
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

bool ObjectHandle::operator==(const unsigned& rhs)
{
	return handle == rhs;
}

void Ps::Crash(Process* ps, char* message, unsigned param)
{
	Device* console = (Device*)Ob::Open("/System/Devices/Console");
	console->Control(CONSOLE_SET_COLOR, BrightWhite);
	console->Control(CONSOLE_SET_BACKGROUND_COLOR, Red);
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
	console->Control(CONSOLE_SET_COLOR, White);
	console->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
	ps->Terminate();
}

unsigned Ps::GetAbsoluteThreadPriority(unsigned handle)
{
	Thread* t;
	if ((t = (Thread*)Ob::GetObjectFromHandle(handle)) && t->type == THREAD)
		return t->GetAbsolutePriority();
	return 0;
}

bool Ps::GetEventStatus(unsigned handle)
{
	Event* e;
	if ((e = (Event*)Ob::GetObjectFromHandle(handle)) && e->type == EVENT)
		return e->GetStatus();
	return false;
}

unsigned Ps::GetMemoryUsage(unsigned handle)
{
	Process* p;
	if ((p = (Process*)Ob::GetObjectFromHandle(handle)) && p->type == PROCESS)
		return p->GetMemoryUsage();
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

int Ps::GetArguments(unsigned handle, char* args[])
{
	Process* p;
	if ((p = (Process*)Ob::GetObjectFromHandle(handle)) && p->type == PROCESS)
	{
		char** arg = 0;
		int num = p->GetArguments(arg);
		arg = p->args;
		char* buf = (char*)MmAllocateVirtualUserMemory();

		int x = 0;
		int i = 0;
		for (i=0; i<num; i++)
		{
			RtlCopyString(buf + x, arg[i], 4096-x);
			args[i] = buf + x;
			x += RtlStringLength(arg[i]) + 1;
		}
		args[++i] = 0;
		return num;
	}
	return INVALID_HANDLE;
}

unsigned Ps::GetCurrentProcessHandle()
{
	ObjectHandle* h = new ObjectHandle(GetCurrentProcess());
	GetCurrentProcess()->handles.push_front(h);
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
		GetCurrentProcess()->handles.push_front(h);
		return h->handle;
	}
	return 0;
}

void Ps::PulseEvent(unsigned handle)
{
	Event* e;
	if ((e = (Event*)Ob::GetObjectFromHandle(handle)) && e->type == EVENT)
		e->Pulse();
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

void Ps::SetEventStatus(unsigned handle, bool status)
{
	Event* e;
	if ((e = (Event*)Ob::GetObjectFromHandle(handle)) && e->type == EVENT)
		e->SetStatus(status);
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
