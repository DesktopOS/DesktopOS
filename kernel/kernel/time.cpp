/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2011 Andrew Harper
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
	Port::Write8(0x70, 10);
	while (Port::Read8(0x71) == 0x80);

	Port::Write8(0x70, 0);
	second = Port::Read8(0x71);
	Port::Write8(0x70, 2);
	minute = Port::Read8(0x71);
	Port::Write8(0x70, 4);
	hour = Port::Read8(0x71);
	Port::Write8(0x70, 7);
	day = Port::Read8(0x71);
	Port::Write8(0x70, 8);
	month = Port::Read8(0x71);
	Port::Write8(0x70, 9);
	year = Port::Read8(0x71);
	Port::Write8(0x70, 50);
	century = Port::Read8(0x71);

	time->second = (unsigned char)BCDtoInteger(second);
	time->minute = (unsigned char)BCDtoInteger(minute);
	time->hour = (unsigned char)BCDtoInteger(hour);
	time->day = (unsigned char)BCDtoInteger(day);
	time->month = (unsigned char)BCDtoInteger(month);
	time->year = BCDtoInteger(century) * 100 + BCDtoInteger(year);
}
