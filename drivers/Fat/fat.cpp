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
FatInfo* info;
//unsigned char tempbuf[37000];

extern "C" 
{
	void AddDevice();
	int GetNextCluster(int);
	int ClusterToSector(unsigned short);
	Object* Query(Object* device, void* object, QueryType type, unsigned char* buffer, int start, int length);
	void FilenameToDOS(char*, char*);
	int SectorToCluster(unsigned short);
}


extern "C" void InitializeDriver(Driver* driver)
{
	drv = driver;
	AddDevice();
}

extern "C" void AddDevice()
{
	Device* dev = new Device("/Floppy Disk", drv);
	dev->extra = new FatInfo;
	info = (FatInfo*)(dev->extra);

	info->drive = (Device*)Ob::Open("/System/Devices/Floppy");
	info->drive->Read(info->bpb, 0);

	unsigned short* RootEntCnt = (unsigned short*)(info->bpb + 17);
	unsigned short* BytsPerSec = (unsigned short*)(info->bpb + 11);
	unsigned short* ResvdSecCnt = (unsigned short*)(info->bpb + 14);
	unsigned char* NumFATs = (unsigned char*)(info->bpb + 16);
	unsigned short* FATSz = (unsigned short*)(info->bpb + 22);
	int RootDirSectors = ((*RootEntCnt*32) + (*BytsPerSec-1)) / *BytsPerSec;
	info->FirstDataSector = *ResvdSecCnt + (*NumFATs * *FATSz) + RootDirSectors;
	info->FirstRootDirSecNum = *ResvdSecCnt + (*NumFATs * *FATSz);

	//Debug("info AddDevice()", (unsigned)&info);
	//Debug("info->FirstDataSector AddDevice()", (unsigned)&info->FirstDataSector);
}

Object* Query(Object* device, void* path, QueryType type, unsigned char* buffer, int start, int length)
{
	/*Debug("query", 0);
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 0x13);
	Debug((char*)(info->bpb));
	info->drive->Read(info->bpb, 300);
	Debug((char*)(info->bpb));*/
	//int a = info->FirstRootDirSecNum;
	//int b = info->FirstDataSector;
	//Device* d = info->drive;
	//Debug("info AddDevice()", (unsigned)&info);
	//Debug("info->FirstDataSector AddDevice()", (unsigned)&info->FirstDataSector);
	//Panic("OK so far");
	if (type == QUERY_READ)
	{
		int clus;
		//Debug("0", (unsigned)&temp);
		((Object*)path)->GetAttribute("$CLUSTER", &clus);
		//Debug("0.5");
		//int clus = temp;
		//delete temp;
		//Debug("0.8");
		int sect = ClusterToSector(clus);
		unsigned char* tempbuf = new unsigned char[((Object*)path)->GetSize()];
		
		//Debug("1");
		info->drive->Read(tempbuf, sect);
		int o = 512;
		//Debug("2");
		while ((clus = GetNextCluster(clus)) != 0xFFF)
		{
			//Debug("x", clus);
			sect = ClusterToSector(clus);
			info->drive->Read((tempbuf+o), sect);
			o += 512;
		}
		//Debug("3");
		int n=0;
		if (length == -1)
			length = ((Object*)path)->GetSize();
		//Debug("3.5");
		for (int i=start; i<(start+length); i++)
			buffer[n++] = tempbuf[i];
		//Debug("4");
		delete tempbuf;
		return 0;
	}
	else if (type == QUERY_OPEN)
	{
		//Panic("OPEN");
		char ch;
		int i = 0;
		char* temp = new char[256];
		int t = 0;
		int current = info->FirstRootDirSecNum;
		unsigned char* buf = new unsigned char[512];
		char* buf2 = new char[12];
		char fatName[12];
		int filestartcluster;
		char* pth = (char*)path;

		//Debug("1");
	
		while (ch = pth[i++])
		{
			if (ch == '/')
			{
				temp[t] = 0;
				FilenameToDOS(fatName, temp);
				/*Debug("1.1", (unsigned)buf);
				Object* flp = Ob::Open("/System/Devices/Floppy");
				Debug("1.11");
				flp->Read(buf, 0);
				Debug("1.12");
				Debug("1.1", (unsigned)buf2);
				for (int zz=0; zz<512; zz++)
					buf2[zz] = 6;
				Debug("1.2");*/
				info->drive->Read(buf, current);
				//Debug("1.3");
				for (int x=0; x<512; x+=32)
				{
					if (buf[x] != 0 && buf[x] != 0xe5)
					{
						for (int y=0; y<11; y++)
							buf2[y] = buf[x+y];
						buf2[11] = 0;
						if (Runtime::CompareString(buf2, fatName))
						{
							unsigned h = (unsigned char)*(buf+x+27);
							unsigned l = (unsigned char)*(buf+x+26);
							filestartcluster = (h<<=8) + l;
							//Debug("1.7");
							current = ClusterToSector(filestartcluster);
							temp[0] = 0;
							t = 0;
							break;
						}
					}
				}
				if (t)
				{
					//Debug("2");
					current = SectorToCluster(current);
					while ((current = GetNextCluster(current)) != 0xFFF)
					{
						info->drive->Read(buf, ClusterToSector(current));
						for (int x=0; x<512; x+=32)
						{
							if (buf[x] != 0 && buf[x] != 0xe5)
							{
								for (int y=0; y<11; y++)
									buf2[y] = buf[x+y];
								buf2[11] = 0;
								if (Runtime::CompareString(buf2, fatName))
								{
									unsigned h = (unsigned char)*(buf+x+27);
									unsigned l = (unsigned char)*(buf+x+26);
									filestartcluster = (h<<=8) + l;
									current = ClusterToSector(filestartcluster);
									temp[0] = 0;
									t = 0;
									goto outOfLoop;
								}
							}
						}
					}
					current = ClusterToSector(current);
				}
				outOfLoop:
				if (t)
				{
					Debug("NOT FOUND");
					Panic("NOT FOUND");
					delete temp;
					delete buf;
					delete buf2;
					return 0;
				}
			}
			else
				temp[t++] = ch;
		}

		//Debug("3");
		temp[t] = 0;
		FilenameToDOS(fatName, temp);
		info->drive->Read(buf, current);
		for (int x=0; x<512; x+=32)
		{
			if (buf[x] != 0 && buf[x] != 0xe5)
			{
				for (int y=0; y<11; y++)
					buf2[y] = buf[x+y];
				buf2[11] = 0;
				if (Runtime::CompareString(buf2, fatName))
				{
					/*if (type == QUERY_GET_NEXT_CHILD)
					{
						if (x < 480)
						{
							for (int xx = x+32; xx < 512; xx+= 32)
							{
								if (buf[x] != 0 && buf[x] != 0xe5)
								{
									for (int y=0; y<11; y++)
										buf2[y] = buf[x+y];
									buf2[11] = 0;
								*/
					
					if ((unsigned char)*(buf+x+11) == 16)
					{
						//Debug("first");
						/*delete temp;
						delete buf;
						delete buf2;
						return 0;*/

						Panic("!!!!!");
						Object* dir = new Object();
						dir->SetName(buf2);
						dir->query = device;
						delete temp;
						delete buf;
						delete buf2;
						return dir;
					}

					unsigned h2 = (unsigned char)*(buf+x+31);
					unsigned h1 = (unsigned char)*(buf+x+30);
					unsigned h = (unsigned char)*(buf+x+29);
					unsigned l = (unsigned char)*(buf+x+28);
					unsigned size = (h2<<=24) + (h1<<=16) + (h<<=8) + l;
					unsigned hi = (unsigned char)*(buf+x+27);
					unsigned lo = (unsigned char)*(buf+x+26);
					int clus = (hi<<=8) + lo;

					Object* file = new Object();
					file->SetName(buf2);
					file->size = size;
					file->SetAttribute("$CLUSTER", (void*)clus, INTEGER);
					file->query = device;
					//Debug("second");
					delete temp;
					delete buf;
					delete buf2;
					return file;
				}
			}
		}
		while ((filestartcluster = GetNextCluster(filestartcluster)) != 0xFFF)
		{
			info->drive->Read(buf, ClusterToSector(filestartcluster));
			for (int x=0; x<512; x+=32)
			{
				if (buf[x] != 0 && buf[x] != 0xe5)
				{
					for (int y=0; y<11; y++)
						buf2[y] = buf[x+y];
					buf2[11] = 0;
					if (Runtime::CompareString(buf2, fatName))
					{
						Panic("!!!!");
						if ((unsigned char)*(buf+x+11) == 16)
						{
							Object* dir = new Object();
							dir->SetName(buf2);
							dir->query = device;
							//Debug("third");
							delete temp;
							delete buf;
							delete buf2;
							return dir;
						}
						
						unsigned h2 = (unsigned char)*(buf+x+31);
						unsigned h1 = (unsigned char)*(buf+x+30);
						unsigned h = (unsigned char)*(buf+x+29);
						unsigned l = (unsigned char)*(buf+x+28);
						unsigned size = (h2<<=24) + (h1<<=16) + (h<<=8) + l;
						unsigned hi = (unsigned char)*(buf+x+27);
						unsigned lo = (unsigned char)*(buf+x+26);
						int clus = (hi<<=8) + lo;
						
						Object* file = new Object();
						file->SetName(buf2);
						file->size = size;
						file->SetAttribute("$CLUSTER", (void*)clus, INTEGER);
						file->query = device;
						//Debug("fourth");
						delete temp;
						delete buf;
						delete buf2;
						return file;
					}
				}
			}
		}
		return 0;
	}
	else
		return 0;
}

int GetNextCluster(int N)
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

int ClusterToSector(unsigned short N)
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

int SectorToCluster(unsigned short N)
{
	unsigned char* SecPerClus = (unsigned char*)(info->bpb + 13);
	return (N - info->FirstDataSector) / *SecPerClus + 2;
}
