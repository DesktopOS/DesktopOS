/****************	************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Test
* Desktop Core Application
****************************************/

#include <stdio.h>

int main()
{
	puts("Hello world!");
}




/*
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
