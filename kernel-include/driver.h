/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2008 Andrew Harper
* 
* Driver constants and structures
* Desktop Core Component
****************************************/

#ifndef DRIVER_H_1321840
#define DRIVER_H_1321840

#define DriverExport		extern "C"

namespace Kernel
{
	struct DriveInformation
	{
		char serial[21];
		char firmware[9];
		char model[41];
		unsigned short cylinders;
		unsigned short heads;
		unsigned short sectors;
		unsigned short bytesPerSector;
		unsigned size;
		bool hardDrive;
		bool removable;
	};

	enum IdeControl
	{
		ATAPI_EJECT = 0x1b,
		IDE_READ = 0x20,
		ATAPI_READ = 0x28,
		IDE_IDENTIFY = 0xEC
	};

	enum PartitionType
	{
		PARTITION_FAT32 = 0xc
	};
}

#endif
