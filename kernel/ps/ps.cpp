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

Status Ps::TerminateProcess(unsigned handle)
{
	Process* p;
	if ((p = (Process*)Ob::GetObjectFromHandle(handle)) && p->type == PROCESS)
		return p->Terminate();
}

void Ps::GetArguments(Arguments* args)
{
	args->numArguments = Ps::GetCurrentProcess()->numArgs;
	if (args->numArguments)
	{
		Runtime::CopyString(args->arguments, Ps::GetCurrentProcess()->args[0]);
	}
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

void Ps::SetError(Status status)
{
	if (psHasFirstTaskRun)
		GetCurrentThread()->error = status;
}
