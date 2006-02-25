/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Test
* Desktop Core Application
****************************************/

#include <desktop.h>
#include <list>
using namespace Desktop;

int main()
{
	new Driver("/Floppy Disk/Desktop/Drivers/Hard Drive");
	Device* hdd = (Device*)Open("/System/Devices/Hard Drive");
	if (hdd)
	{
		Object* con = Open("/System/Devices/Console");
		con->Write("First HDD sector:\n\n");
		char buffer[512];
		hdd->Read(buffer, 0, 512);
		con->Write(buffer);
	}
}











/*void PrintInfo(Device* dev, int drive);

int main()
{
	new Driver("/Floppy Disk/Desktop/Drivers/Ide");
	Device* ide = (Device*)Open("/System/Devices/Layered/Primary IDE");
	if (ide)
	{
		PrintInfo(ide, 0);
		//PrintInfo(ide, 1);
	}
	ide = (Device*)Open("/System/Devices/Layered/Secondary IDE");
	if (ide)
	{
		PrintInfo(ide, 0);
		//PrintInfo(ide, 1);
	}
}

void PrintInfo(Device* ide, int drive)
{
	DriveInformation* info = new DriveInformation;
	ide->Control(IDE_IDENTIFY, (unsigned)info, drive);
	char buf[32];
	Object* con = Open("/System/Devices/Console");
	con->Write("Serial:            ");
	con->Write(info->serial);
	con->Write("\nFirmware:          ");
	con->Write(info->firmware);
	con->Write("\nModel:             ");
	con->Write(info->model);

	con->Write("\nHard drive:        ");
	(info->hardDrive ? con->Write("Yes") : con->Write("No"));
	con->Write("\nRemovable:         ");
	(info->removable ? con->Write("Yes") : con->Write("No"));

	con->Write("\nCylinders:         ");
	ToString(info->cylinders, buf);
	con->Write(buf);
	con->Write("\nHeads:             ");
	ToString(info->heads, buf);
	con->Write(buf);
	con->Write("\nSectors:           ");
	ToString(info->sectors, buf);
	con->Write(buf);
	con->Write("\nBytes per sector:  ");
	ToString(info->bytesPerSector, buf);
	con->Write(buf);
	con->Write("\nSize:              ");
	ToString(info->size, buf);
	con->Write(buf);
	con->Write(" MB");
	con->Write("\n\n");
}
*/
