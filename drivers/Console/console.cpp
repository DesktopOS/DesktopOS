/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2006 Andrew Harper
* 
* Console driver
* Desktop Core Driver
****************************************/

#include <kernel.h>
using namespace Kernel;

extern "C" void AddDevice();
extern "C" void SetCursorPosition(unsigned short x, unsigned short y);
extern "C" void WriteChar(char chr);
extern "C" void ClearScreen();
extern "C" Status SetBackgroundColor(Color backColor);
extern "C" Status SetColor(Color color);
extern "C" Status Read(IoRequest* ioreq, unsigned char* buffer, int start, int length);
extern "C" Status Write(IoRequest* ioreq, const char* text, int start);
extern "C" Status WriteAtPosition(char* text, int x, int y);
extern "C" Status Control(IoRequest* ioreq, int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4);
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

extern "C" void InitializeDriver(Driver* drv)
{
	driver = drv;
	AddDevice();
}

void AddDevice()
{
	Device* console = new Device("/System/Devices/Console", driver);
	console->extra = new ConsoleInfo;
	info = (ConsoleInfo*)(console->extra);
	info->x = 0;
	info->y = 0;
	info->handleControl = true;
	info->frameBuffer = (unsigned short*)0xC00B8000;
	info->defaultColor = White;
	info->defaultBackColor = (Color)(Black << 4);
	console->size = 2000;
	ClearScreen();
}

Status Read(IoRequest* ioreq, unsigned char* buffer, int start, int length)
{
	IoReadNextDevice(ioreq, buffer, start, length);
	if (start > 2000)
		return OUT_OF_RANGE;
	if (length <= -1 || (start + length > 2000))
		length = 2000;
	unsigned short* ptr = info->frameBuffer + start;
	for (int i = 0; i < length; i++)
		buffer[i] = ptr[i] & 0xFF;
	return OK;
}

void SetCursorPosition(unsigned short x, unsigned short y)
{
	info->x = x;
	info->y = y;
	unsigned char first = (y * 80 + x) >> 8;
	unsigned char second = y * 80 + x;

	IoWritePort(0x03D4, 14);
	IoWritePort(0x03D5, first);
	IoWritePort(0x03D4, 15);
	IoWritePort(0x03D5, second);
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
	SetCursorPosition(0, 0);
}

Status SetBackgroundColor(Color backColor)
{
	info->defaultBackColor = (Color)(backColor << 4);
	return OK;
}

Status SetColor(Color color)
{
	info->defaultColor = color;
	return OK;
}

Status Write(IoRequest* ioreq, const char* text, int start)
{
	for (int i = 0; ; i++)
	{
		if (text[i])
			WriteChar(text[i]);
		else
		{
			IoWriteNextDevice(ioreq, text, start);
			return OK;
		}
	}
	IoWriteNextDevice(ioreq, text, start);
	return OK;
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
				return OK;
			pChar = info->frameBuffer + (y * 80 + x);
		}
		else
			return OK;
	}
}

Status HandleControlCharacters(bool handle)
{
	info->handleControl = handle;
	return OK;
}

Status Control(IoRequest* ioreq, int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
	IoControlNextDevice(ioreq, code, param1, param2, param3, param4);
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
		return OK;
	case CONSOLE_WRITE_CHARACTER:
		WriteChar(param1);
		return OK;
	case CONSOLE_HANDLE_CONTROL_CHARACTERS:
		return HandleControlCharacters(param1);
	default:
		return NOT_IMPLEMENTED;
	}
}
