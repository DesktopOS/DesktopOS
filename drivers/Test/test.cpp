/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Keyboard driver
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

typedef struct
{
	Queue* queue;
	bool caps;
	bool escaped;
	bool num;
	int num1;
	bool scrl;
	bool shift;
	int num2;
} KeyboardInfo;

Device* console;
Driver* drv;
KeyboardInfo* info;

extern "C" void AddDevice();
void T1();
void T2();

extern "C" void InitializeDriver(Driver* driver)
{
	console = (Device*)Ob::Open("/System/Devices/Console");
	drv = driver;
	AddDevice();
}

extern "C" void AddDevice()
{
	Device* dev = new Device("/System/Devices/Test", drv);
	dev->extra = new KeyboardInfo;
	info = (KeyboardInfo*)(dev->extra);

	IoWritePort(0x03D4, 14);
	IoWritePort(0x03D5, 0);
	IoWritePort(0x03D4, 15);
	IoWritePort(0x03D5, 0);

	info->queue = new Queue();
	info->escaped = false;
	info->caps = false;
	info->num = false;
	info->scrl = false;
	info->shift = false;
	info->num1 = 7;
	info->num2 = 14;

	T1();
	T2();
}

void T1()
{
	IoWritePort(0x03D4, 14);
	IoWritePort(0x03D5, 0);
	IoWritePort(0x03D4, 15);
	IoWritePort(0x03D5, 0);
	info->num1 = 14;
	info->num2 = 21;
}

void T2()
{
	IoWritePort(0x03D4, 14);
	IoWritePort(0x03D5, 0);
	IoWritePort(0x03D4, 15);
	IoWritePort(0x03D5, 0);
	info->num2 = 144;
	T1();
	IoWritePort(0x03D4, 14);
	IoWritePort(0x03D5, 0);
	IoWritePort(0x03D4, 15);
	IoWritePort(0x03D5, 0);
	info->num1 = 9;
}
