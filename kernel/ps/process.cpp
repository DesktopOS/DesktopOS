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
	threads = new TreeIterator(this);
	Runtime::CopyString(image, path);
	Runtime::CopyString(name, "/Processes/Temporary");
	Create();
}

Status Process::Create()
{
	Console* c = (Console*)Ob::Open("/Devices/Console");
	char buf[32];
	Object::Create();
	Object* dir = (Object*)GetParent();
	if (!dir->GetChild()->GetSibling())
	{
		Runtime::CopyString(name, "System");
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
				if (!Memory::AllocateVirtualPageAtAddress(seg->virt_adr, pages))
					return OUT_OF_MEMORY;
				Runtime::ToString(seg->virt_adr, buf, 16);
				c->WriteLine(buf);
				Runtime::ToString(seg->disk_size, buf, 16);
				c->WriteLine(buf);
				Runtime::ToString(seg->mem_size, buf, 16);
				c->WriteLine(buf);
				Runtime::ToString(seg->offset, buf, 16);
				c->WriteLine(buf);
				Runtime::ToString((unsigned)elf->entry, buf, 16);
				c->WriteLine(buf);
				c->WriteChar(*(chr+0x94));
				f->Read((unsigned char*)seg->virt_adr, seg->offset, seg->disk_size);
				c->WriteChar(*(chr+0x94));
				//c->WriteChar(*chr);
				/*if (seg->mem_size > seg->disk_size)
				{
					//j = add_section(task, 0x10 | (seg->flags & 7), seg->virt_adr + seg->disk_size, seg->mem_size - seg->disk_size, seg->offset);
					if (!Memory::AllocateVirtualPageAtAddress(seg->virt_adr + seg->disk_size))
						return OUT_OF_MEMORY;
					if (j != 0)
						return j;
				}*/
			}
		}
		new Thread(elf->entry, this);
	}
	return Ok;
}
