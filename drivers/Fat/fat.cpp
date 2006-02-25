/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Virtual file system
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

typedef struct
{
	Device* drive;
	int FirstRootDirSecNum;
	int FirstDataSector;
	unsigned char bpb[512];
} FatInfo;

Driver* drv;

extern "C"
{
	void AddDevice();
	int GetNextCluster(int, FatInfo* info);
	int ClusterToSector(unsigned short, FatInfo* info);
	Status Mount(Driver* driver, Device* disk, const char* directory);
	Object* Query(IoRequest* ioreq, void* object, QueryType type, unsigned char* buffer, int start, int length);
	void FilenameToDOS(char*, char*);
	int SectorToCluster(unsigned short, FatInfo* info);
}


extern "C" void InitializeDriver(Driver* driver)
{
	drv = driver;
}

Status Mount(Driver* driver, Device* disk, const char* directory)
{
	Device* dev = new Device(directory, driver);
	dev->query = dev;
	dev->canHaveChildren = true;

	dev->extra = new FatInfo;
	FatInfo* info = (FatInfo*)(dev->extra);

	info->drive = disk;
	info->drive->Read(info->bpb, 0);

	unsigned short* RootEntCnt = (unsigned short*)(info->bpb + 17);
	unsigned short* BytsPerSec = (unsigned short*)(info->bpb + 11);
	unsigned short* ResvdSecCnt = (unsigned short*)(info->bpb + 14);
	unsigned char* NumFATs = (unsigned char*)(info->bpb + 16);
	unsigned short* FATSz = (unsigned short*)(info->bpb + 22);
	int RootDirSectors = ((*RootEntCnt*32) + (*BytsPerSec-1)) / *BytsPerSec;
	info->FirstDataSector = *ResvdSecCnt + (*NumFATs * *FATSz) + RootDirSectors;
	info->FirstRootDirSecNum = *ResvdSecCnt + (*NumFATs * *FATSz);
	dev->SetAttribute("$CLUSTER", (void*)SectorToCluster(info->FirstRootDirSecNum, info), INTEGER);
	return OK;
}

Object* Query(IoRequest* ioreq, void* path, QueryType type, unsigned char* buffer, int start, int length)
{
	Device* device = ioreq->device;
	FatInfo* info = (FatInfo*)(ioreq->device->extra);
	if (type == QUERY_READ)
	{
		int clus;
		((Object*)path)->GetAttribute("$CLUSTER", &clus, 0);
		int sect = ClusterToSector(clus, info);
		unsigned char* tempbuf = new unsigned char[((Object*)path)->GetSize()+512];
		
		info->drive->Read(tempbuf, sect);
		int o = 512;
		while ((clus = GetNextCluster(clus, info)) != 0xFFF)
		{
			sect = ClusterToSector(clus, info);
			info->drive->Read((tempbuf+o), sect);
			o += 512;
		}
		int n=0;
		if (length == -1)
			length = ((Object*)path)->GetSize();
		for (int i=start; i<(start+length); i++)
			buffer[n++] = tempbuf[i];
		delete tempbuf;
		return 0;
	}
	else if (type == QUERY_GET_NEXT_CHILD)
	{
		unsigned short currentCluster, currentSector;
		unsigned char* buf = new unsigned char[512];
		char* lfn = new char[262];
		lfn[0] = 0;
		char buf2[12];
		int idx = 0, lfnIdx;
		((Object*)path)->GetAttribute("$CLUSTER", &currentCluster, 0);

		do
		{
			currentSector = ClusterToSector(currentCluster, info);
			info->drive->Read(buf, currentSector);

			for (int x=0; x<512; x+=32)
			{
				if (buf[x] == 0)
				{
					delete lfn;
					delete buf;
					return 0;
				}
				if ((unsigned char)*(buf+x+11) == 15)
				{
					if (idx == start)
					{
						lfnIdx = ((buf[x] && 0x2f) - 1) * 13;
						lfn[lfnIdx++] = buf[x+1];		// 1
						lfn[lfnIdx++] = buf[x+3];
						lfn[lfnIdx++] = buf[x+5];
						lfn[lfnIdx++] = buf[x+7];
						lfn[lfnIdx++] = buf[x+9];		// 5
						lfn[lfnIdx++] = buf[x+14];
						lfn[lfnIdx++] = buf[x+16];
						lfn[lfnIdx++] = buf[x+18];
						lfn[lfnIdx++] = buf[x+20];
						lfn[lfnIdx++] = buf[x+22];		// 10
						lfn[lfnIdx++] = buf[x+24];
						lfn[lfnIdx++] = buf[x+28];
						lfn[lfnIdx++] = buf[x+30];
						
						if (buf[x] && 0x40)
							lfn[lfnIdx] = 0;
					}
				}
				else if (buf[x] != 0xe5 && buf[x] != '.')
				{
					if (idx == start)
					{
						if ((unsigned char)*(buf+x+11) == 16)
						{
							unsigned hi = (unsigned char)*(buf+x+27);
							unsigned lo = (unsigned char)*(buf+x+26);
							currentCluster = (hi<<=8) + lo;

							Object* dir = new Object();
							if (lfn[0])
								dir->SetName(lfn);
							else
							{
								for (int y=0; y<11; y++)
									buf2[y] = buf[x+y];
								buf2[11] = 0;
								dir->SetName(buf2);
							}
							dir->SetAttribute("$CLUSTER", (void*)currentCluster, INTEGER);
							dir->query = device;
							delete buf;
							delete lfn;
							return dir;
						}

						unsigned h2 = (unsigned char)*(buf+x+31);
						unsigned h1 = (unsigned char)*(buf+x+30);
						unsigned h = (unsigned char)*(buf+x+29);
						unsigned l = (unsigned char)*(buf+x+28);
						unsigned size = (h2<<=24) + (h1<<=16) + (h<<=8) + l;
						unsigned hi = (unsigned char)*(buf+x+27);
						unsigned lo = (unsigned char)*(buf+x+26);
						currentCluster = (hi<<=8) + lo;

						Object* file = new Object();
						if (lfn[0])
							file->SetName(lfn);
						else
						{
							for (int y=0; y<11; y++)
								buf2[y] = buf[x+y];
							buf2[11] = 0;
							file->SetName(buf2);
						}
						file->size = size;
						file->canHaveChildren = false;
						file->SetAttribute("$CLUSTER", (void*)currentCluster, INTEGER);
						file->query = device;
						delete buf;
						delete lfn;
						return file;
					}

					idx++;
				}
			}
		}
		while ((currentCluster = GetNextCluster(currentCluster, info)) != 0xFFF);
	}
	else if (type == QUERY_OPEN)
	{
		char ch;
		int i = 0, t = 0, lfnIdx;
		char* temp = new char[262];
		char* tempUpper = new char[262];
		unsigned short currentSector = info->FirstRootDirSecNum;
		unsigned short currentCluster = SectorToCluster(currentSector, info);
		unsigned char* buf = new unsigned char[512];
		char* lfn = new char[262];
		char* lfnUpper = new char[262];
		lfn[0] = 0;
		char buf2[12];
		char fatName[12];
		char* pth = (char*)path;

outOfLoop:
		while (ch = pth[i++])
		{
			if (ch == '/')
			{
				temp[t] = 0;
				Runtime::ToUppercase(tempUpper, temp);
				FilenameToDOS(fatName, temp);

				do
				{
					currentSector = ClusterToSector(currentCluster, info);
					info->drive->Read(buf, currentSector);

					for (int x=0; x<512; x+=32)
					{
						if (buf[x] == 0)
						{
							delete temp;
							delete tempUpper;
							delete lfn;
							delete lfnUpper;
							delete buf;
							return 0;
						}
						if ((unsigned char)*(buf+x+11) == 15)
						{
							lfnIdx = ((buf[x] && 0x2f) - 1) * 13;
							lfn[lfnIdx++] = buf[x+1];		// 1
							lfn[lfnIdx++] = buf[x+3];
							lfn[lfnIdx++] = buf[x+5];
							lfn[lfnIdx++] = buf[x+7];
							lfn[lfnIdx++] = buf[x+9];		// 5
							lfn[lfnIdx++] = buf[x+14];
							lfn[lfnIdx++] = buf[x+16];
							lfn[lfnIdx++] = buf[x+18];
							lfn[lfnIdx++] = buf[x+20];
							lfn[lfnIdx++] = buf[x+22];		// 10
							lfn[lfnIdx++] = buf[x+24];
							lfn[lfnIdx++] = buf[x+28];
							lfn[lfnIdx++] = buf[x+30];
							
							if (buf[x] && 0x40)
								lfn[lfnIdx] = 0;
						}
						else if (buf[x] != 0xe5)
						{
							if (lfn[0])
							{
								Runtime::ToUppercase(lfnUpper, lfn);
								lfn[0] = 0;
								if (Runtime::CompareString(lfnUpper, tempUpper))
								{
									unsigned h = (unsigned char)*(buf+x+27);
									unsigned l = (unsigned char)*(buf+x+26);
									currentCluster = (h<<=8) + l;
									temp[0] = 0;
									t = 0;
									goto outOfLoop;
								}
							}
							else
							{
								for (int y=0; y<11; y++)
									buf2[y] = buf[x+y];
								buf2[11] = 0;
								if (Runtime::CompareString(buf2, fatName))
								{
									unsigned h = (unsigned char)*(buf+x+27);
									unsigned l = (unsigned char)*(buf+x+26);
									currentCluster = (h<<=8) + l;
									temp[0] = 0;
									t = 0;
									goto outOfLoop;
								}
							}
						}
					}
				}
				while ((currentCluster = GetNextCluster(currentCluster, info)) != 0xFFF);
				
				delete temp;
				delete tempUpper;
				delete lfn;
				delete lfnUpper;
				delete buf;
				return 0;
			}
			else
				temp[t++] = ch;
		}

		temp[t] = 0;
		lfn[0] = 0;
		Runtime::ToUppercase(tempUpper, temp);
		FilenameToDOS(fatName, temp);

		do
		{
			currentSector = ClusterToSector(currentCluster, info);
			info->drive->Read(buf, currentSector);

			for (int x=0; x<512; x+=32)
			{
				if (buf[x] == 0)
				{
					delete temp;
					delete tempUpper;
					delete lfn;
					delete lfnUpper;
					delete buf;
					return 0;
				}
				if ((unsigned char)*(buf+x+11) == 15)
				{
					lfnIdx = ((buf[x] && 0x2f) - 1) * 13;
					lfn[lfnIdx++] = buf[x+1];		// 1
					lfn[lfnIdx++] = buf[x+3];
					lfn[lfnIdx++] = buf[x+5];
					lfn[lfnIdx++] = buf[x+7];
					lfn[lfnIdx++] = buf[x+9];		// 5
					lfn[lfnIdx++] = buf[x+14];
					lfn[lfnIdx++] = buf[x+16];
					lfn[lfnIdx++] = buf[x+18];
					lfn[lfnIdx++] = buf[x+20];
					lfn[lfnIdx++] = buf[x+22];		// 10
					lfn[lfnIdx++] = buf[x+24];
					lfn[lfnIdx++] = buf[x+28];
					lfn[lfnIdx++] = buf[x+30];
					
					if (buf[x] && 0x40)
						lfn[lfnIdx] = 0;
				}
				else if (buf[x] != 0xe5)
				{
					if (lfn[0])
					{
						Runtime::ToUppercase(lfnUpper, lfn);
						if (Runtime::CompareString(lfnUpper, tempUpper))
						{
							if ((unsigned char)*(buf+x+11) == 16)
							{
								unsigned hi = (unsigned char)*(buf+x+27);
								unsigned lo = (unsigned char)*(buf+x+26);
								currentCluster = (hi<<=8) + lo;

								Object* dir = new Object();
								dir->SetName(lfn);
								dir->SetAttribute("$CLUSTER", (void*)currentCluster, INTEGER);
								dir->query = device;
								delete temp;
								delete tempUpper;
								delete lfn;
								delete lfnUpper;
								delete buf;
								return dir;
							}

							unsigned h2 = (unsigned char)*(buf+x+31);
							unsigned h1 = (unsigned char)*(buf+x+30);
							unsigned h = (unsigned char)*(buf+x+29);
							unsigned l = (unsigned char)*(buf+x+28);
							unsigned size = (h2<<=24) + (h1<<=16) + (h<<=8) + l;
							unsigned hi = (unsigned char)*(buf+x+27);
							unsigned lo = (unsigned char)*(buf+x+26);
							currentCluster = (hi<<=8) + lo;

							Object* file = new Object();
							file->SetName(lfn);
							file->size = size;
							file->canHaveChildren = false;
							file->SetAttribute("$CLUSTER", (void*)currentCluster, INTEGER);
							file->query = device;
							delete temp;
							delete tempUpper;
							delete lfn;
							delete lfnUpper;
							delete buf;
							return file;
						}
						lfn[0] = 0;
					}
					else
					{
						for (int y=0; y<11; y++)
							buf2[y] = buf[x+y];
						buf2[11] = 0;
						if (Runtime::CompareString(buf2, fatName))
						{
							if ((unsigned char)*(buf+x+11) == 16)
							{
								unsigned hi = (unsigned char)*(buf+x+27);
								unsigned lo = (unsigned char)*(buf+x+26);
								currentCluster = (hi<<=8) + lo;

								Object* dir = new Object();
								dir->SetName(buf2);
								dir->SetAttribute("$CLUSTER", (void*)currentCluster, INTEGER);
								dir->query = device;
								delete temp;
								delete tempUpper;
								delete lfn;
								delete lfnUpper;
								delete buf;
								return dir;
							}

							unsigned h2 = (unsigned char)*(buf+x+31);
							unsigned h1 = (unsigned char)*(buf+x+30);
							unsigned h = (unsigned char)*(buf+x+29);
							unsigned l = (unsigned char)*(buf+x+28);
							unsigned size = (h2<<=24) + (h1<<=16) + (h<<=8) + l;
							unsigned hi = (unsigned char)*(buf+x+27);
							unsigned lo = (unsigned char)*(buf+x+26);
							currentCluster = (hi<<=8) + lo;

							Object* file = new Object();
							file->SetName(buf2);
							file->size = size;
							file->canHaveChildren = false;
							file->SetAttribute("$CLUSTER", (void*)currentCluster, INTEGER);
							file->query = device;
							delete temp;
							delete tempUpper;
							delete lfn;
							delete lfnUpper;
							delete buf;
							return file;
						}
					}
				}
			}
		}
		while ((currentCluster = GetNextCluster(currentCluster, info)) != 0xFFF);
	}
	
	return 0;
}

int GetNextCluster(int N, FatInfo* info)
{
	unsigned char* buffer = new unsigned char[1024];
	int FATOffset = N + (N / 2);
	unsigned short* ResvdSecCnt = (unsigned short*)(info->bpb + 14);
	unsigned short* BytsPerSec = (unsigned short*)(info->bpb + 11);
	int ThisFATSecNum = *ResvdSecCnt + (FATOffset / *BytsPerSec);
	int ThisFATEntOffset = FATOffset % *BytsPerSec;
	info->drive->Read(buffer, ThisFATSecNum);
	info->drive->Read((buffer+512), ThisFATSecNum+1);
	unsigned short FAT12ClusEntryVal = (unsigned char)*(buffer+ThisFATEntOffset);
	FAT12ClusEntryVal += ((unsigned char)*(buffer+ThisFATEntOffset+1))<<8;
	if (N & 0x0001)
		FAT12ClusEntryVal = FAT12ClusEntryVal >> 4;
	else
		FAT12ClusEntryVal = FAT12ClusEntryVal & 0x0FFF;
	delete buffer;
	return (int)FAT12ClusEntryVal;
}

int ClusterToSector(unsigned short N, FatInfo* info)
{
	unsigned char* SecPerClus = (unsigned char*)(info->bpb + 13);
	return ((N-2) * *SecPerClus) + info->FirstDataSector;
}

void FilenameToDOS(char* dest, char* src)
{
	int z = 0;
	bool dot = false;
	int count = 0;
	for (int y=0; y<11; y++)
	{
		if (src[y] == '.')
		{
			if (y<8)
			{
				for (; z<8; z++)
					dest[z] = ' ';
			}
			dot = true;
			count = 0;
		}
		else if (src[y] == 0)
		{
			if (dot && count < 3)
			{
				for (y=count; y<3; y++)
					dest[z++] = ' ';
				break;
			}
			if (!dot)
			{
				for (y=count; y<11; y++)
					dest[z++] = ' ';
				break;
			}
		}
		else
		{
            dest[z++] = src[y];
			count++;
		}
	}
	dest[11] = 0;
	Runtime::ToUppercase(dest, dest);
}

int SectorToCluster(unsigned short N, FatInfo* info)
{
	unsigned char* SecPerClus = (unsigned char*)(info->bpb + 13);
	return (N - info->FirstDataSector) / *SecPerClus + 2;
}
