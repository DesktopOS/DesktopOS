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
	void PrintSector(unsigned char*);
	class Fat12 : public Device
	{
	public:
		Fat12(char*, Floppy*);
		void Test();
		int GetNextCluster(int);
		int ClusterToSector(unsigned short);
		Object* Query(char*);
		void FilenameToDOS(char*, char*);
	private:
		Floppy* device;
		int FirstRootDirSecNum;
		int FirstDataSector;
		unsigned char bpb[512];
	};

	class File : public Object
	{
	public:
		File(char*, unsigned char*, unsigned);
		void Read(unsigned char*, bool append = false);
		unsigned GetSize();
	private:
		unsigned char* filebuffer;
		unsigned size;
	};
}

#endif
