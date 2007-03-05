/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* FAT file system
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

char listing[5][30] = { "Hello",
						"there",
						"Angela!",
						"\01 \02 \01 \02 \01",
						0 };


DriverExport Status InitializeDriver(Driver* driver)
{
	for (unsigned* i=(unsigned*)0xC0000000; i<(unsigned*)0xC0100000; (char*)i++)
	{
		if (*i == 0x44494D50 || *i == 0x504D4944 || *i == 0x4D504449)
			Panic("PMID", (unsigned)i);
	}
	Device* dev = new Device("/Test", driver);
	dev->canHaveChildren = true;
	dev->query = dev;
	return OK;
}

DriverExport Object* Query(IoRequest* ioreq, void* path, QueryType type, char* buffer, int length, unsigned start)
{
	if (type == QUERY_GET_NEXT_CHILD)
	{
		if (length < 4)
		{
			Object* file = new Object();
			file->SetName(listing[length]);
			file->query = ioreq->device;
			return file;
		}
		return 0;
	}
	return 0;
}
