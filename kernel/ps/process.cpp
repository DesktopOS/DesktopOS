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
		new Thread(&IdleLoop, this);
	}
	else
	{
		char num[32];
		Runtime::ToString(id, num);
		Runtime::CopyString(name, num);
		File* f = (File*)Ob::Open(image);
		if (!f)
			return FILE_NOT_FOUND;
		Runtime::CopyString(processName, f->GetName());
		unsigned char* img = (unsigned char*)Memory::Allocate(f->GetSize());
		f->Read(img);
		ElfHeader* elf = (ElfHeader*)img;
		ElfSegment* seg;
		if (elf->magic[0] != 0x7F || elf->magic[1] != 'E' || elf->magic[2] != 'L' || elf->magic[3] != 'F')
			return INVALID_IMAGE;
		if (elf->bitness != 1 ||	elf->endian != 1 ||	elf->ver_1 != 1 || elf->file_type != 2 || elf->machine != 3 || elf->ver_2 != 1)
			return INVALID_IMAGE;
		img += elf->phtab_offset;
		for(int i = 0; i < elf->num_phs; i++)
		{
			seg = (ElfSegment*)(img + elf->phtab_ent_size * i);
			if(seg->type == 2 || seg->type == 5)
				return INVALID_IMAGE;
			else if(seg->type == 1)
			{
				unsigned char* chr = (unsigned char*)seg->virt_adr;
				int pages = (seg->mem_size % 4096 ? 1 : 0) + seg->mem_size / 4096;
				Memory::AllocateVirtualPageAtAddress(seg->virt_adr, pages);
				f->Read((unsigned char*)seg->virt_adr, seg->offset, seg->disk_size);
			}
		}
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
