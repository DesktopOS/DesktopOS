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

Process::Process(char* path)
{
	Runtime::CopyString(image, path);
	Runtime::CopyString(name, "/Processes/Temporary");
	Create();
}

Status Process::Create()
{
	Object::Create();
	Object* dir = (Object*)GetParent();
	TreeIterator itr = new TreeIterator(dir);
	if (!itr.GetNextChild())
	{
		Runtime::CopyString(name, "System");
		new Thread(this, &IdleLoop);
	}
	else
	{
		char num[32];
		Runtime::ToString(id, num);
		Runtime::CopyString(name, num);
		if (!(File* f = Ob::Open(image)))
			return FILE_NOT_FOUND;
		unsigned char* img = Memory::Allocate(f->GetSize());
		f->Read(img);
		ElfHeader* elf = img;
		ElfSegment* seg;
		if (elf->magic[0] != 0x7F || elf->magic[1] != 'E' || elf->magic[2] != 'L' || elf->magic[3] != 'F')
			return INVALID_IMAGE;
		if (elf->bitness != 1 ||	elf->endian != 1 ||	elf->ver_1 != 1 || elf->file_type != 2 || elf->machine != 3 || elf->ver_2 != 1)
			return INVALID_IMAGE;
		image += elf->phtab_offset;
		for(i = 0; i < elf->num_phs; i++)
		{
			seg = (ElfSegment*)(image + elf->phtab_ent_size * i);
			if(seg->type == 2 || seg->type == 5)
				return INVALID_IMAGE;
			else if(seg->type == 1)
			{
				if (!Memory::AllocateVirtualPageAtAddress(seg->virt_adr));
				f->Read(seg->virt_adr, seg->offset, seg->disk_size);
				//j = add_section(task, 0x08 | (seg->flags & 7), seg->virt_adr, seg->disk_size, seg->offset);
				if (j != 0)
					return j;
				if (seg->mem_size > seg->disk_size)
				{
					//j = add_section(task, 0x10 | (seg->flags & 7), seg->virt_adr + seg->disk_size, seg->mem_size - seg->disk_size, seg->offset);
					if (j != 0)
						return j;
				}
			}
		}
		new Thread(this, elf->entry);
	}
	return Ok;
}
