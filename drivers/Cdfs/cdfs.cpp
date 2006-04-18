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

typedef struct
{
	Object* drive;
	unsigned short blockSize;
	unsigned size;
} CdfsInfo;


DriverExport Status Mount(Driver* driver, Object* image, const char* directory)
{
	Device* dev = new Device(directory, driver);
	if (!dev)
		return Ps::GetError();
	dev->query = dev;
	dev->canHaveChildren = true;
	CdfsInfo* info = new CdfsInfo;
	dev->extra = info;
	info->drive = image;
	
	char* pvd = new char[2048];
	unsigned long* lpvd = (unsigned long*)pvd;
	image->Read(pvd, 2048, 0x8000);
	if (pvd[1] != 'C' || pvd[2] != 'D' || pvd[3] != '0' || pvd[4] != '0' || pvd[5] != '1')
		return INVALID_FILESYSTEM;

	dev->size = lpvd[20];
	info->size = size;
	dev->blockSize = (unsigned short)lpvd[32];
	return OK;
}

DriverExport Object* Query(IoRequest* ioreq, void* path, QueryType type, char* buffer, int length, unsigned start)
{
	return 0;
}
