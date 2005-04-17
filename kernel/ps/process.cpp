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

		pageDirectory = (unsigned*)Memory::Allocate(4096);
		unsigned* systemPagedir = (unsigned*)0xFFC00000;
		*(pageDirectory+768) = *(systemPagedir+768);
		*(pageDirectory+769) = *(systemPagedir+769);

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
