/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Virtual file system
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

Fat12::Fat12(char* name, Floppy* device)
: Device(name)
{
	this->device = device;
	device->Read(0, bpb);

	unsigned short* RootEntCnt = (unsigned short*)(bpb + 17);
	unsigned short* BytsPerSec = (unsigned short*)(bpb + 11);
	unsigned short* ResvdSecCnt = (unsigned short*)(bpb + 14);
	unsigned char* NumFATs = (unsigned char*)(bpb + 16);
	unsigned short* FATSz = (unsigned short*)(bpb + 22);
	int RootDirSectors = ((*RootEntCnt*32) + (*BytsPerSec-1)) / *BytsPerSec;
	int FirstDataSector = *ResvdSecCnt + (*NumFATs * *FATSz) + RootDirSectors;
	FirstRootDirSecNum = *ResvdSecCnt + (*NumFATs * *FATSz);
	/*Console* c = (Console*)Ob::Open("/Devices/Console");
	char buf[512];
	Runtime::ToString(*ResvdSecCnt, buf);
	c->WriteLine(buf);*/
}

void Fat12::Test()
{
	Console* c = (Console*)Ob::Open("/Devices/Console");
	unsigned char buf[512];
	char buf2[512];
	device->Read(FirstRootDirSecNum, buf);
	for (int i=0; i<512; i+=32)
	{
		if (buf[i] != 0 && buf[i] != 0xe5)
			c->WriteLine((buf+i));
	}
	device->Read(FirstRootDirSecNum+1, buf);
	for (int i=0; i<512; i+=32)
	{
		if (buf[i] != 0 && buf[i] != 0xe5)
			c->WriteLine((buf+i));
	}
	device->Read(FirstRootDirSecNum+2, buf);
	for (int i=0; i<512; i+=32)
	{
		if (buf[i] != 0 && buf[i] != 0xe5)
			c->WriteLine((buf+i));
	}
	/*int clus = GetCluster((int)*(buf+90));
	Runtime::ToString(clus, buf2);*/
	c->WriteLine(buf);
}

int Fat12::GetCluster(int N)
{
	unsigned char buffer[1024];
	int FATOffset = N + (N / 2);
	unsigned short* ResvdSecCnt = (unsigned short*)(bpb + 14);
	unsigned short* BytsPerSec = (unsigned short*)(bpb + 11);
	int ThisFATSecNum = *ResvdSecCnt + (FATOffset / *BytsPerSec);
	int ThisFATEntOffset = FATOffset % *BytsPerSec;
	device->Read(ThisFATSecNum, buffer);
	device->Read(ThisFATSecNum, buffer+512);
	unsigned short FAT12ClusEntryVal = (unsigned short)*(buffer+ThisFATEntOffset);
	if (N & 0x0001)
		FAT12ClusEntryVal = FAT12ClusEntryVal >> 4;
	else
		FAT12ClusEntryVal = FAT12ClusEntryVal & 0x0FFF;
	return (int)FAT12ClusEntryVal;
	/*for (int i=0; i<512; i++)
		SecBuff[i] = buffer[i];*/
}
