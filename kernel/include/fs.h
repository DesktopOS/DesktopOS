/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* File system
* Desktop Core Component
****************************************/

#ifndef FS_H_131F1E3
#define FS_H_131F1E3

#include <io.h>

namespace Kernel
{
	class File : public Object
	{
	public:
		File(char*, unsigned char*, unsigned);
		void Read(unsigned char*, int start=0, int length=-1);
		unsigned GetSize();
	
		unsigned directory;
		unsigned char* filebuffer;
		unsigned size;
	};
	
	class Fat12 : public Device
	{
	public:
		Fat12(char*, Floppy*);
		int GetNextCluster(int);
		int ClusterToSector(unsigned short);
		void ReadFile(File* file, unsigned char* buffer, int start = 0, int length = -1);
		Object* Query(void* object, QueryType type=QUERY_OPEN, unsigned char* buffer=0);
		void FilenameToDOS(char*, char*);
		int SectorToCluster(unsigned short);
	private:
		Floppy* device;
		int FirstRootDirSecNum;
		int FirstDataSector;
		unsigned char bpb[512];
		LinkedList* iterator;
	};

	namespace Fs
	{
		unsigned GetSize(unsigned handle);
		void Read(unsigned handle, unsigned char*, int start=0, int length=-1);
	}
}

#endif
