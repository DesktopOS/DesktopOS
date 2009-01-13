/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2009 Andrew Harper
*
* Console driver
* Desktop Core Driver
****************************************/

#include <debug.h>
#include <kernel.h>
#include <io.h>
#include <process.h>
using namespace Kernel;

void SetCursorPosition(unsigned short x, unsigned short y);
void WriteChar(char chr);
void ClearScreen();
Status SetBackgroundColor(Color backColor);
Status SetColor(Color color);
Status WriteAtPosition(char* text, int x, int y);
Status HandleControlCharacters(bool handle);

typedef struct
{
	int x, y;
	unsigned short* frameBuffer;
	Color defaultColor, defaultBackColor;
	bool handleControl;
} ConsoleInfo;

Driver* driver;
ConsoleInfo* info;

class T1
{
public:
	virtual void hello() {};
};
class T2 : public T1 {};


DriverExport Status InitializeDriver(Driver* drv)
{
	/*T1* p = new T1();
	//typeid(p);
	//while (1);
	T2* t2 = dynamic_cast<T2*>(p);
	if (t2)
		Panic("Is a T2!");*/

	driver = drv;
	Device* console = new Device("/System/Devices/Console", driver);
	if (!console)
		return GetError();
	console->extra = new ConsoleInfo;
	info = (ConsoleInfo*)(console->extra);
	info->x = 0;
	info->y = 0;
	info->handleControl = true;
	info->frameBuffer = (unsigned short*)0xC00B8000;
	info->defaultColor = White;
	info->defaultBackColor = (Color)(Black << 4);
	console->size = 2000;
	DbgPrintf("Console created");
	console->SetAttribute("$NotSeekable", (void*)true, BOOLEAN);
	DbgPrintf("Console attribute set");
	ClearScreen();
	return STATUS_OK;
}

DriverExport fileoffset Read(IoRequest* ioreq, char* buffer, fileoffset length, fileoffset start)
{
	if (!ioreq || !buffer || length < 0 || start < 0)
		return STATUS_INVALID_PARAMETER;

	IoReadNextDevice(ioreq, buffer, length, start);

	if (start >= 2000) {
		buffer[0] = 0;
		return 0;
	}

	if ((start + length) >= 2000) {
		length = 2000 - start;
	}

	unsigned short* ptr = info->frameBuffer;
	for (fileoffset i = start; i < length; i++)
		buffer[i] = ptr[i] & 0xFF;
	return length;
}

void SetCursorPosition(unsigned short x, unsigned short y)
{
	unsigned short pos = y * 80 + x;

	IoWritePort(0x03D4, 0xF);
	IoWritePort(0x03D5, (unsigned char)(pos & 0xFF));
	IoWritePort(0x03D4, 0xE);
	IoWritePort(0x03D5, (unsigned char)(pos>>8 & 0xFF));
}

void WriteChar(char chr)
{
	unsigned short* pChar;

	pChar = info->frameBuffer + (info->y * 80 + info->x);
	if (info->handleControl)
	{
		switch (chr)
		{
			case '\n':
				info->x = 0;
				info->y++;
				break;
			case '\r':
				info->x = 0;
				break;
			case 8:
				if (info->x == 0)
				{
					if (info->y > 0)
					{
						info->y--;
						info->x = 79;
						*(pChar-1) = ((unsigned char)' ' | info->defaultColor | info->defaultBackColor);
					}
				}
				else
				{
					info->x--;
					*(pChar-1) = ((unsigned char)' ' | info->defaultColor | info->defaultBackColor);
				}
				break;
			default:
				info->x++;
				*pChar = ((unsigned char)chr | info->defaultColor | info->defaultBackColor);
		}
	}
	else
	{
		info->x++;
		*pChar = ((unsigned char)chr | info->defaultColor | info->defaultBackColor);
	}

	if (info->x > 79)
	{
		info->x = 0;
		info->y++;
	}
	if (info->y > 24)
	{
		info->y = 24;
		for (int i=0; i<1920; i++)
			info->frameBuffer[i] = info->frameBuffer[i+80];
		for (int i=1920; i<2000; i++)
			info->frameBuffer[i] = ' ';
	}
	SetCursorPosition(info->x, info->y);
}

void ClearScreen()
{
	SetBackgroundColor(Black);
	SetColor(White);
	unsigned short filler = (info->defaultBackColor | (unsigned short)' ');
	for (int i = 0; i < 2000; i++)
		info->frameBuffer[i] = filler;
	info->x = 0;
	info->y = 0;
	SetCursorPosition(0, 0);
}

Status SetBackgroundColor(Color backColor)
{
	info->defaultBackColor = (Color)(backColor << 4);
	return STATUS_OK;
}

Status SetColor(Color color)
{
	info->defaultColor = color;
	return STATUS_OK;
}

DriverExport fileoffset Write(IoRequest* ioreq, const char* buffer, fileoffset length, fileoffset start)
{
	DbgPrintf("Console write length %lld, start %lld", length, start);
	if (!ioreq || !buffer || length < -1) {
		return STATUS_INVALID_PARAMETER;
	}

	bool checkNull = false;
	if (length == -1) {
		checkNull = true;
		length = LONG_LONG_MAX;
	}

	fileoffset i;
	for (i = 0; i < length; i++)
	{
		if (!checkNull || buffer[i]) {
			WriteChar(buffer[i]);
		} else {
			goto WriteNext;
		}
	}

WriteNext:
	IoWriteNextDevice(ioreq, buffer, length, start);
	return length;
}

Status WriteAtPosition(char* text, int x, int y)
{
	unsigned short* pChar = info->frameBuffer + (y * 80 + x);
	for (int i = 0; ; i++)
	{
		if (text[i])
		{
			switch (text[i])
			{
				case '\n':
					x = 0;
					y++;
					break;
				case '\r':
					x = 0;
					break;
				default:
					x++;
					*pChar = ((unsigned char)text[i] | info->defaultColor | info->defaultBackColor);
			}
			if (x > 79)
			{
				x = 0;
				y++;
			}
			if (y > 24)
				return STATUS_OK;
			pChar = info->frameBuffer + (y * 80 + x);
		}
		else
			return STATUS_OK;
	}
}

Status HandleControlCharacters(bool handle)
{
	info->handleControl = handle;
	return STATUS_OK;
}

DriverExport int Control(IoRequest* ioreq, int code, int param1, int param2, int param3, int param4, int param5)
{
	IoControlNextDevice(ioreq, code, param1, param2, param3, param4, param5);
	switch (code)
	{
	case CONSOLE_SET_COLOR:
		return SetColor((Color)param1);
	case CONSOLE_SET_BACKGROUND_COLOR:
		return SetBackgroundColor((Color)param1);
	case CONSOLE_WRITE_AT_POSITION:
		return WriteAtPosition((char*)param1, (int)param2, (int)param3);
	case CONSOLE_CLEAR_SCREEN:
		ClearScreen();
		return STATUS_OK;
	case CONSOLE_WRITE_CHARACTER:
		WriteChar(param1);
		return STATUS_OK;
	case CONSOLE_HANDLE_CONTROL_CHARACTERS:
		return HandleControlCharacters(param1);
	default:
		return STATUS_NOT_IMPLEMENTED;
	}
}
