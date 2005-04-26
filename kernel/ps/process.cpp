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

Process::Process(char* path)
{
	threads = new TreeIterator(this);
	handles = new LinkedList();
	pageTables = new LinkedList();
	system = false;
	time = 0;
	Runtime::CopyString(image, path);
	Runtime::CopyString(name, "/Processes/Temporary");
	Create();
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
	return Ok;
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
	console->SetDefaultColor(Color::BrightWhite);
	console->WriteLine("\n****************************************", Color::BrightWhite);
	console->Write("**  Exception in process ");
	console->WriteLine(ps->processName);
	console->Write("**  ----------------------------------\n** ");
	console->Write(message);
	if (param)
	{
		char buf[32];
		Runtime::ToString(param, buf, 16);
		console->Write(" (");
		console->Write(buf);
		console->Write(")");
	}
	console->WriteLine("\n****************************************\n\n", Color::BrightWhite);
	GetCurrentThread()->Terminate();
}
