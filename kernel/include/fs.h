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
	class Fat12 : public Device
	{
	public:
		Fat12(char*, Floppy*);
		void Test();
		int GetCluster(int);
	private:
		Floppy* device;
		int FirstRootDirSecNum;
		unsigned char bpb[512];
	};
}

#endif
