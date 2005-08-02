/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Console driver
* Desktop Core Component
****************************************/

#include <kernel.h>
using namespace Kernel;

void Console::SetCursorPosition(unsigned short x, unsigned short y)
{
	Port* p = (Port*)Ob::Open("/System/Devices/Port");
	this->x = x;
	this->y = y;
	unsigned char first = (y * 80 + x) >> 8;
	unsigned char second = y * 80 + x;

	p->Write(0x03D4, 14);
	p->Write(0x03D5, first);
	p->Write(0x03D4, 15);
	p->Write(0x03D5, second);
}

void Console::WriteChar(char chr)
{
	unsigned short* pChar;
	
	pChar = frameBuffer + (y * 80 + x);
	switch (chr)
	{
		case '\n':
			x = 0;
			y++;
			break;
		case 8:
			if (x == 0)
			{
				if (y > 0)
				{
					y--;
					x = 79;
					*(pChar-1) = ((unsigned char)' ' | defaultColor | defaultBackColor);
				}
			}
			else
			{
				x--;
				*(pChar-1) = ((unsigned char)' ' | defaultColor | defaultBackColor);
			}
			break;
		default:
			x++;
			*pChar = ((unsigned char)chr | defaultColor | defaultBackColor);
	}
	if (x > 79)
	{
		x = 0;
		y++;
	}
	if (y > 24)
	{
		y = 24;
		for (int i=0; i<1920; i++)
			frameBuffer[i] = frameBuffer[i+80];
		for (int i=1920; i<2000; i++)
			frameBuffer[i] = ' ';
	}
	SetCursorPosition(x,y);
}

void Console::ClearScreen()
{
	unsigned short filler = (defaultBackColor | (unsigned short)' ');
	for (int i = 0; i < 2000; i++)
		frameBuffer[i] = filler;
	SetCursorPosition(0, 0);
}

Console::Console(char* name)
: Device(name)
{
	x = 0;
	y = 0;
	frameBuffer = (unsigned short*)0xC00B8000;
	defaultColor = White;
	defaultBackColor = (Color)(Black << 4);
	ClearScreen();
}

Status Console::SetBackgroundColor(Color backColor)
{
	defaultBackColor = (Color)(backColor << 4);
	return OK;
}

Status Console::SetColor(Color color)
{
	defaultColor = color;
	return OK;
}

Status Console::Write(char* text)
{
	for (int i = 0; ; i++)
	{
		if (text[i])
			WriteChar(text[i]);
		else
			return OK;
	}
}

Status Console::WriteAtPosition(char* text, int x, int y)
{
	unsigned short* pChar = frameBuffer + (y * 80 + x);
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
				default:
					x++;
					*pChar = ((unsigned char)text[i] | defaultColor | defaultBackColor);
			}
			if (x > 79)
			{
				x = 0;
				y++;
			}
			if (y > 24)
				return OK;
			pChar = frameBuffer + (y * 80 + x);
		}
		else
			return OK;
	}
}

Status Console::Control(int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4)
{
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
	default:
		return NOT_IMPLEMENTED;
	}
}
