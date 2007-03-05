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
	int FatType;

	unsigned short BPB_BytsPerSec;
	unsigned short BPB_FATSz16;
	unsigned BPB_FATSz32;
	unsigned char BPB_NumFATs;
	unsigned short BPB_ResvdSecCnt;
	unsigned BPB_RootClus;
	unsigned short BPB_RootEntCnt;
	unsigned char BPB_SecPerClus;
	unsigned short BPB_TotSec16;
	unsigned BPB_TotSec32;
	unsigned CountofClusters;
	unsigned DataSec;
	unsigned FATSz;
	unsigned FirstDataSector;
	unsigned FirstRootDirSecNum;
	unsigned RootDirSectors;
	unsigned TotSec;
} FatInfo;

int ClusterToSector(FatInfo* info, int cluster);
char* DOStoFilename(char* dest, const char* src, bool lowercase = false);
int GetNextCluster(FatInfo* info, int cluster);
int SectorToCluster(FatInfo* info, int sector);


DriverExport Status Mount(Driver* driver, Object* image, const char* directory)
{
	Device* dev = new Device(directory, driver);
	if (!dev)
		return Ps::GetError();
	dev->query = dev;
	dev->canHaveChildren = true;
	FatInfo* info = new FatInfo;
	dev->extra = info;
	info->drive = image;
	char* bpb = new char[512];
	image->Read(bpb, 512);
	unsigned char s1, s2, s3, s4;

	s2 = bpb[18];
	s1 = bpb[17];
	info->BPB_RootEntCnt = (s2 << 8) + s1;

	s2 = bpb[12];
	s1 = bpb[11];
	info->BPB_BytsPerSec = (s2 << 8) + s1;
	if (info->BPB_BytsPerSec != 512 && info->BPB_BytsPerSec != 1024 && info->BPB_BytsPerSec != 2048 && info->BPB_BytsPerSec != 4096)
		return INVALID_FILESYSTEM;
	
	info->RootDirSectors = ((info->BPB_RootEntCnt * 32) + (info->BPB_BytsPerSec - 1)) / info->BPB_BytsPerSec;

	s2 = bpb[23];
	s1 = bpb[22];
	info->BPB_FATSz16 = (s2 << 8) + s1;

	s4 = bpb[39];
	s3 = bpb[38];
	s2 = bpb[37];
	s1 = bpb[36];
	info->BPB_FATSz32 = (s4 << 24) + (s3 << 16) + (s2 << 8) + s1;

	if (info->BPB_FATSz16 != 0)
		info->FATSz = info->BPB_FATSz16;
	else
		info->FATSz = info->BPB_FATSz32;

	s2 = bpb[15];
	s1 = bpb[14];
	info->BPB_ResvdSecCnt = (s2 << 8) + s1;
	info->BPB_NumFATs = bpb[16];
	info->FirstDataSector = info->BPB_ResvdSecCnt + (info->BPB_NumFATs * info->FATSz) + info->RootDirSectors;
	info->BPB_SecPerClus = bpb[13];
	if (bpb[13] != 1 && bpb[13] != 2 && bpb[13] != 4 && bpb[13] != 8 && bpb[13] != 16 && bpb[13] != 32 && bpb[13] != 64 && (unsigned char)bpb[13] != 128)
		return INVALID_FILESYSTEM;

	s2 = bpb[20];
	s1 = bpb[19];
	info->BPB_TotSec16 = (s2 << 8) + s1;
	
	if ((unsigned char)bpb[21] != 0xFF && ((unsigned char)bpb[21] < 0xF8 && (unsigned char)bpb[21] != 0xF0))
		return INVALID_FILESYSTEM;

	s4 = bpb[35];
	s3 = bpb[34];
	s2 = bpb[33];
	s1 = bpb[32];
	info->BPB_TotSec32 = (s4 << 24) + (s3 << 16) + (s2 << 8) + s1;

	if (info->BPB_TotSec16 != 0)
		info->TotSec = info->BPB_TotSec16;
	else
		info->TotSec = info->BPB_TotSec32;
	info->DataSec = info->TotSec - (info->BPB_ResvdSecCnt + (info->BPB_NumFATs * info->FATSz) + info->RootDirSectors);
	info->CountofClusters = info->DataSec / info->BPB_SecPerClus;

	if (info->CountofClusters < 4085)
		info->FatType = 12;
	else if (info->CountofClusters < 65525)
		info->FatType = 16;
	else
		info->FatType = 32;

	s4 = bpb[47];
	s3 = bpb[46];
	s2 = bpb[45];
	s1 = bpb[44];
	info->BPB_RootClus = (s4 << 24) + (s3 << 16) + (s2 << 8) + s1;

	if (info->FatType != 32)
		info->FirstRootDirSecNum = info->BPB_ResvdSecCnt + (info->BPB_NumFATs * info->BPB_FATSz16);
	else
		info->FirstRootDirSecNum = ClusterToSector(info, info->BPB_RootClus);

	dev->SetAttribute("$CLUSTER", (void*)SectorToCluster(info, info->FirstRootDirSecNum), INTEGER);
	return OK;
}

DriverExport Object* Query(IoRequest* ioreq, void* path, QueryType type, char* buffer, int length, unsigned start)
{
	Device* device = ioreq->device;
	FatInfo* info = (FatInfo*)(ioreq->device->extra);
	int eof;
	if (info->FatType == 32)
		eof = 0xFFFFFF8;
	else if (info->FatType == 16)
		eof = 0xFFF8;
	else
		eof = 0xFF8;
	if (type == QUERY_READ)
	{
		if (((Object*)path)->canHaveChildren)
		{
			if (length != 0)
				buffer[0] = 0;
			return 0;
		}
		int clus;
		((Object*)path)->GetAttribute("$CLUSTER", &clus, 0);
		int sect = ClusterToSector(info, clus);
		char* tempbuf = new char[((Object*)path)->GetSize()+info->BPB_SecPerClus*512];
		
		info->drive->Read(tempbuf, info->BPB_SecPerClus * 512, sect * 512);
		int o = info->BPB_SecPerClus*512;
		while ((clus = GetNextCluster(info, clus)) < eof)
		{
			sect = ClusterToSector(info, clus);
			info->drive->Read((tempbuf+o), info->BPB_SecPerClus * 512, sect * 512);
			o += info->BPB_SecPerClus*512;
		}
		int n=0;
		if (length == -1)
			length = ((Object*)path)->GetSize();
		for (unsigned i=start; i<(start+length); i++)
			buffer[n++] = tempbuf[i];
		delete[] tempbuf;
		return 0;
	}
	else if (type == QUERY_WRITE)
	{
		int clus;
		((Object*)path)->GetAttribute("$CLUSTER", &clus, 0);
		int sect = ClusterToSector(info, clus);		
		int o = 0;

		do
		{
			sect = ClusterToSector(info, clus);
			info->drive->Write((buffer+o), sect * 512, info->BPB_SecPerClus * 512);
			o += info->BPB_SecPerClus*512;
		} while ((clus = GetNextCluster(info, clus)) < eof);

		return 0;
	}
	else if (type == QUERY_GET_NEXT_CHILD)
	{
		int currentCluster, currentSector;
		char* buf = new char[info->BPB_SecPerClus*512];
		char* lfn = new char[262];
		lfn[0] = 0;
		char buf2[13];
		char fatName[13];
		int idx = 0, lfnIdx;
		((Object*)path)->GetAttribute("$CLUSTER", &currentCluster, 0);

		do
		{
			currentSector = ClusterToSector(info, currentCluster);
			info->drive->Read(buf, info->BPB_SecPerClus * 512, currentSector * 512);

			for (int x=0; x<512*info->BPB_SecPerClus; x+=32)
			{
				if (buf[x] == 0)
				{
					delete[] lfn;
					delete[] buf;
					return 0;
				}
				if ((unsigned char)*(buf+x+11) == 15)
				{
					if (idx == length)
					{
						lfnIdx = ((buf[x] & 0x2f) - 1) * 13;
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
						
						if (buf[x] & 0x40)
							lfn[lfnIdx] = 0;
					}
				}
				else if ((unsigned char)buf[x] != 0xe5 && buf[x] != '.' && buf[x+11] != 8)
				{
					if (idx == length)
					{
						if ((unsigned char)*(buf+x+11) & 16)
						{
							unsigned h2 = (unsigned char)*(buf+x+21);
							unsigned h = (unsigned char)*(buf+x+20);
							unsigned l2 = (unsigned char)*(buf+x+27);
							unsigned l = (unsigned char)*(buf+x+26);
							currentCluster = (h2 << 24) + (h << 16) + (l2 << 8) + l;
							currentCluster &= 0xFFFFFFF;

							Object* dir = new Object();
							if (lfn[0])
								dir->SetName(lfn);
							else
							{
								for (int y=0; y<11; y++)
									buf2[y] = buf[x+y];
								DOStoFilename(fatName, buf2, (char)*(buf+12));
								dir->SetName(fatName);
							}
							dir->SetAttribute("$CLUSTER", (void*)currentCluster, INTEGER);
							dir->query = device;
							dir->persistent = false;
							delete[] buf;
							delete[] lfn;
							return dir;
						}

						unsigned h2 = (unsigned char)*(buf+x+31);
						unsigned h = (unsigned char)*(buf+x+30);
						unsigned l2 = (unsigned char)*(buf+x+29);
						unsigned l = (unsigned char)*(buf+x+28);
						unsigned size = (h2<<24) + (h<<16) + (l2<<8) + l;
						h2 = (unsigned char)*(buf+x+21);
						h = (unsigned char)*(buf+x+20);
						l2 = (unsigned char)*(buf+x+27);
						l = (unsigned char)*(buf+x+26);
						currentCluster = (h2 << 24) + (h << 16) + (l2 << 8) + l;
						currentCluster &= 0xFFFFFFF;

						Object* file = new Object();
						if (lfn[0])
							file->SetName(lfn);
						else
						{
							for (int y=0; y<11; y++)
								buf2[y] = buf[x+y];
							DOStoFilename(fatName, buf2, (char)*(buf+12));
							file->SetName(fatName);
						}
						file->size = size;
						file->canHaveChildren = false;
						file->SetAttribute("$CLUSTER", (void*)currentCluster, INTEGER);
						file->query = device;
						file->persistent = false;
						delete[] buf;
						delete[] lfn;
						return file;
					}

					idx++;
				}
			}
		}
		while ((currentCluster = GetNextCluster(info, currentCluster)) < eof);
	}
	else if (type == QUERY_OPEN)
	{
		char ch;
		int i = 0, t = 0, lfnIdx;
		char* temp = new char[262];
		char* tempUpper = new char[262];
		int currentSector = info->FirstRootDirSecNum;
		int currentCluster = SectorToCluster(info, currentSector);
		char* buf = new char[info->BPB_SecPerClus*512];
		char* lfn = new char[262];
		char* lfnUpper = new char[262];
		lfn[0] = 0;
		char buf2[13];
		char fatName[13];
		char* pth = (char*)path;

outOfLoop:
		while ((ch = pth[i++]))
		{
			if (ch == '/')
			{
				temp[t] = 0;
				Runtime::ToUppercase(tempUpper, temp);
				
				do
				{
					currentSector = ClusterToSector(info, currentCluster);
					info->drive->Read(buf, info->BPB_SecPerClus * 512, currentSector * 512);

					for (int x=0; x<512*info->BPB_SecPerClus; x+=32)
					{
						if (buf[x] == 0)
						{
							delete[] temp;
							delete[] tempUpper;
							delete[] lfn;
							delete[] lfnUpper;
							delete[] buf;
							return 0;
						}
						if ((unsigned char)*(buf+x+11) == 15)
						{
							lfnIdx = ((buf[x] & 0x2f) - 1) * 13;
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
							
							if (buf[x] & 0x40)
								lfn[lfnIdx] = 0;
						}
						else if ((unsigned char)buf[x] != 0xe5 && buf[x+11] != 8)
						{
							if (lfn[0])
							{
								Runtime::ToUppercase(lfnUpper, lfn);
								lfn[0] = 0;
								if (Runtime::CompareString(lfnUpper, tempUpper))
								{
									unsigned h2 = (unsigned char)*(buf+x+21);
									unsigned h = (unsigned char)*(buf+x+20);
									unsigned l2 = (unsigned char)*(buf+x+27);
									unsigned l = (unsigned char)*(buf+x+26);
									currentCluster = (h2 << 24) + (h << 16) + (l2 << 8) + l;
									currentCluster &= 0xFFFFFFF;
									temp[0] = 0;
									t = 0;
									goto outOfLoop;
								}
							}
							
							for (int y=0; y<11; y++)
								buf2[y] = buf[x+y];
							DOStoFilename(fatName, buf2);
							if (Runtime::CompareString(tempUpper, fatName))
							{
								unsigned h2 = (unsigned char)*(buf+x+21);
								unsigned h = (unsigned char)*(buf+x+20);
								unsigned l2 = (unsigned char)*(buf+x+27);
								unsigned l = (unsigned char)*(buf+x+26);
								currentCluster = (h2 << 24) + (h << 16) + (l2 << 8) + l;
								currentCluster &= 0xFFFFFFF;
								temp[0] = 0;
								t = 0;
								goto outOfLoop;
							}
						}
					}
				}
				while ((currentCluster = GetNextCluster(info, currentCluster)) < eof);
				
				delete[] temp;
				delete[] tempUpper;
				delete[] lfn;
				delete[] lfnUpper;
				delete[] buf;
				return 0;
			}
			else
				temp[t++] = ch;
		}

		temp[t] = 0;
		lfn[0] = 0;
		Runtime::ToUppercase(tempUpper, temp);

		do
		{
			currentSector = ClusterToSector(info, currentCluster);
			info->drive->Read(buf, info->BPB_SecPerClus * 512, currentSector * 512);

			for (int x=0; x<512*info->BPB_SecPerClus; x+=32)
			{
				if (buf[x] == 0)
				{
					delete[] temp;
					delete[] tempUpper;
					delete[] lfn;
					delete[] lfnUpper;
					delete[] buf;
					return 0;
				}
				if ((unsigned char)*(buf+x+11) == 15)
				{
					lfnIdx = ((buf[x] & 0x2f) - 1) * 13;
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
					
					if (buf[x] & 0x40)
						lfn[lfnIdx] = 0;
				}
				else if ((unsigned char)buf[x] != 0xe5 && buf[x+11] != 8)
				{
					if (lfn[0])
					{
						Runtime::ToUppercase(lfnUpper, lfn);
						if (Runtime::CompareString(lfnUpper, tempUpper))
						{
							if ((unsigned char)*(buf+x+11) & 16)
							{
								unsigned h2 = (unsigned char)*(buf+x+21);
								unsigned h = (unsigned char)*(buf+x+20);
								unsigned l2 = (unsigned char)*(buf+x+27);
								unsigned l = (unsigned char)*(buf+x+26);
								currentCluster = (h2 << 24) + (h << 16) + (l2 << 8) + l;
								currentCluster &= 0xFFFFFFF;

								Object* dir = new Object();
								dir->SetName(lfn);
								dir->SetAttribute("$CLUSTER", (void*)currentCluster, INTEGER);
								dir->query = device;
								dir->persistent = false;
								delete[] temp;
								delete[] tempUpper;
								delete[] lfn;
								delete[] lfnUpper;
								delete[] buf;
								return dir;
							}

							unsigned h2 = (unsigned char)*(buf+x+31);
							unsigned h = (unsigned char)*(buf+x+30);
							unsigned l2 = (unsigned char)*(buf+x+29);
							unsigned l = (unsigned char)*(buf+x+28);
							unsigned size = (h2<<24) + (h<<16) + (l2<<8) + l;
							h2 = (unsigned char)*(buf+x+21);
							h = (unsigned char)*(buf+x+20);
							l2 = (unsigned char)*(buf+x+27);
							l = (unsigned char)*(buf+x+26);
							currentCluster = (h2 << 24) + (h << 16) + (l2 << 8) + l;
							currentCluster &= 0xFFFFFFF;

							Object* file = new Object();
							file->SetName(lfn);
							file->size = size;
							file->canHaveChildren = false;
							file->SetAttribute("$CLUSTER", (void*)currentCluster, INTEGER);
							file->query = device;
							file->persistent = false;
							delete[] temp;
							delete[] tempUpper;
							delete[] lfn;
							delete[] lfnUpper;
							delete[] buf;
							return file;
						}
						lfn[0] = 0;
					}
					
					for (int y=0; y<11; y++)
						buf2[y] = buf[x+y];
					DOStoFilename(fatName, buf2);
					if (Runtime::CompareString(tempUpper, fatName))
					{
						if ((unsigned char)*(buf+x+11) & 16)
						{
							unsigned h2 = (unsigned char)*(buf+x+21);
							unsigned h = (unsigned char)*(buf+x+20);
							unsigned l2 = (unsigned char)*(buf+x+27);
							unsigned l = (unsigned char)*(buf+x+26);
							currentCluster = (h2 << 24) + (h << 16) + (l2 << 8) + l;
							currentCluster &= 0xFFFFFFF;

							Object* dir = new Object();
							if ((unsigned char)*(buf+x+12))
								RtlToLowercase(buf2, buf2);
							dir->SetName(buf2);
							dir->SetAttribute("$CLUSTER", (void*)currentCluster, INTEGER);
							dir->query = device;
							dir->persistent = false;
							delete[] temp;
							delete[] tempUpper;
							delete[] lfn;
							delete[] lfnUpper;
							delete[] buf;
							return dir;
						}

						unsigned h2 = (unsigned char)*(buf+x+31);
						unsigned h = (unsigned char)*(buf+x+30);
						unsigned l2 = (unsigned char)*(buf+x+29);
						unsigned l = (unsigned char)*(buf+x+28);
						unsigned size = (h2<<24) + (h<<16) + (l2<<8) + l;
						h2 = (unsigned char)*(buf+x+21);
						h = (unsigned char)*(buf+x+20);
						l2 = (unsigned char)*(buf+x+27);
						l = (unsigned char)*(buf+x+26);
						currentCluster = (h2 << 24) + (h << 16) + (l2 << 8) + l;
						currentCluster &= 0xFFFFFFF;

						Object* file = new Object();
						if ((unsigned char)*(buf+x+12))
							RtlToLowercase(buf2, buf2);
						file->SetName(buf2);
						file->size = size;
						file->canHaveChildren = false;
						file->SetAttribute("$CLUSTER", (void*)currentCluster, INTEGER);
						file->query = device;
						file->persistent = false;
						delete[] temp;
						delete[] tempUpper;
						delete[] lfn;
						delete[] lfnUpper;
						delete[] buf;
						return file;
					}
				}
			}
		}
		while ((currentCluster = GetNextCluster(info, currentCluster)) < eof);
	}
	
	return 0;
}


int ClusterToSector(FatInfo* info, int N)
{
	return ((N - 2) * info->BPB_SecPerClus) + info->FirstDataSector;
}

char* DOStoFilename(char* dest, const char* src, bool lowercase)
{
	int n=0;
	for (int i=0; i<8; i++)
	{
		if (src[i] != ' ')
			dest[n++] = src[i];
	}

	bool ext = false;
	for (int i=8; i<11; i++)
	{
		if (src[i] != ' ')
		{
			if (!ext)
			{
				dest[n++] = '.';
				ext = true;
			}
			dest[n++] = src[i];
		}
	}
	dest[n] = 0;
	if (lowercase)
		RtlToLowercase(dest, dest);
	return dest;
}

int SectorToCluster(FatInfo* info, int N)
{
	return ((N - info->FirstDataSector) / info->BPB_SecPerClus) + 2;
}

int GetNextCluster(FatInfo* info, int N)
{
	if (info->FatType == 12)
	{
		char* buffer = new char[1024];

		int FATOffset = N + (N / 2);
		int ThisFATSecNum = info->BPB_ResvdSecCnt + (FATOffset / info->BPB_BytsPerSec);
		int ThisFATEntOffset = FATOffset % info->BPB_BytsPerSec;
		info->drive->Read(buffer, 512, ThisFATSecNum * 512);
		info->drive->Read((buffer+512), 512, (ThisFATSecNum+1) * 512);
		unsigned short FAT12ClusEntryVal = (unsigned char)*(buffer+ThisFATEntOffset);
		FAT12ClusEntryVal += ((unsigned char)*(buffer+ThisFATEntOffset+1))<<8;
		if (N & 0x0001)
			FAT12ClusEntryVal = FAT12ClusEntryVal >> 4;
		else
			FAT12ClusEntryVal = FAT12ClusEntryVal & 0x0FFF;
		delete[] buffer;
		return FAT12ClusEntryVal;
	}
	else if (info->FatType == 16)
	{
		char* buffer = new char[512];

		int FATOffset = N * 2;
		int ThisFATSecNum = info->BPB_ResvdSecCnt + (FATOffset / info->BPB_BytsPerSec);
		int ThisFATEntOffset = FATOffset % info->BPB_BytsPerSec;
		info->drive->Read(buffer, 512, ThisFATSecNum * 512);
		unsigned short FAT16ClusEntryVal = (unsigned char)*(buffer+ThisFATEntOffset);
		FAT16ClusEntryVal += ((unsigned char)*(buffer+ThisFATEntOffset+1))<<8;
		delete[] buffer;
		return FAT16ClusEntryVal;
	}
	else
	{
		char* buffer = new char[512];

		int FATOffset = N * 4;
		int ThisFATSecNum = info->BPB_ResvdSecCnt + (FATOffset / info->BPB_BytsPerSec);
		int ThisFATEntOffset = FATOffset % info->BPB_BytsPerSec;
		info->drive->Read(buffer, 512, ThisFATSecNum * 512);
		unsigned FAT32ClusEntryVal = (unsigned char)*(buffer+ThisFATEntOffset);
		FAT32ClusEntryVal += ((unsigned char)*(buffer+ThisFATEntOffset+1))<<8;
		FAT32ClusEntryVal += ((unsigned char)*(buffer+ThisFATEntOffset+2))<<16;
		FAT32ClusEntryVal += (((unsigned char)*(buffer+ThisFATEntOffset+3))<<24);
		FAT32ClusEntryVal &= 0xFFFFFFF;
		delete[] buffer;
		return FAT32ClusEntryVal;
	}
}
