/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Process
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;
using namespace Kernel::Ps;

unsigned psNextHandle;
extern Object* obRoot;
extern Queue* psRunQueue[32];

Process::Process(char* path, bool wait)
{
	type = PROCESS;
	threads = new TreeIterator(this);
	handles = new LinkedList();
	pageTables = new LinkedList();
	system = false;
	time = 0;
	this->wait = true;
	Runtime::CopyString(image, path);
	Runtime::CopyString(name, "/Processes/Temporary");
	status = Create();
	if (status != OK)
		return;
	if (wait)
		Wait();
}

Status Process::Create()
{
	Object::Create();
	Object* dir = (Object*)GetParent();
	if (!dir->GetChild()->GetSibling())
	{
		Runtime::CopyString(name, "System");
		Runtime::CopyString(processName, "System");
		pageDirectory = (unsigned*)0xC0110000;
		physPagedir = (unsigned*)0x110000;
		system = true;
		currentDir = obRoot;
		new Thread(&IdleLoop, this, IDLE);
	}
	else
	{
		char num[32];
		Runtime::ToString(id, num);
		Runtime::CopyString(name, num);
		file = (File*)Ob::Open(image);
		if (!file)
			return FILE_NOT_FOUND;
		currentDir = Ob::Open("/FileSystem/Desktop");
		Runtime::CopyString(processName, file->GetName());
		unsigned char* img = (unsigned char*)Memory::Allocate(file->GetSize());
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

void Process::GetProcessName(char* name)
{
	Runtime::CopyString(name, processName);
}

ObjectHandle::ObjectHandle(Object* object)
{
	handle = psNextHandle++;
	this->object = object;
}

bool Process::IsSystem()
{
	return system;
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
	GetCurrentProcess()->Terminate();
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
		psRunQueue[t->priority]->FindAndDequeue(t);
	}
	Io::EnableInterrupts();
	if (GetCurrentProcess() == this)
		Yield();
	return OK;
}

Status Ps::TerminateProcess(unsigned handle)
{
	Process* p;
	if ((p = (Process*)Ob::GetObjectFromHandle(handle)) && p->type == PROCESS)
		return p->Terminate();
}

unsigned Ps::GetCurrentProcessHandle()
{
	ObjectHandle* h = new ObjectHandle(GetCurrentProcess());
	GetCurrentProcess()->handles->AddItem(h);
	return h->handle;
}
