/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* System clock support
* Desktop Core Component
****************************************/

#include <io.h>
#include <kernel.h>
using namespace Kernel;

long long keCurrentTime;

void Kernel::GetCurrentTime(Time* time)
{
	unsigned char second, minute, hour, day, month, year, century;
	IoWritePort(0x70, 10);
	while (IoReadPort(0x71) == 0x80);

	IoWritePort(0x70, 0);
	second = IoReadPort(0x71);
	IoWritePort(0x70, 2);
	minute = IoReadPort(0x71);
	IoWritePort(0x70, 4);
	hour = IoReadPort(0x71);
	IoWritePort(0x70, 7);
	day = IoReadPort(0x71);
	IoWritePort(0x70, 8);
	month = IoReadPort(0x71);
	IoWritePort(0x70, 9);
	year = IoReadPort(0x71);
	IoWritePort(0x70, 50);
	century = IoReadPort(0x71);

	time->second = (unsigned char)BCDtoInteger(second);
	time->minute = (unsigned char)BCDtoInteger(minute);
	time->hour = (unsigned char)BCDtoInteger(hour);
	time->day = (unsigned char)BCDtoInteger(day);
	time->month = (unsigned char)BCDtoInteger(month);
	time->year = BCDtoInteger(century) * 100 + BCDtoInteger(year);
}
