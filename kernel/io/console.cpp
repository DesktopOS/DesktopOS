/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Console driver
* Desktop Core Component
****************************************/

#include <io.h>
#include <rtl.h>
using namespace Kernel;

void Console::SetCursorPosition(unsigned short x, unsigned short y)
{
	Port* p = (Port*)Ob::Open("/Devices/Port");
	this->x = x;
	this->y = y;
	unsigned char first = (y * 80 + x) >> 8;
	unsigned char second = y * 80 + x;

	p->Write(0x03D4, 14);
	p->Write(0x03D5, first);
	p->Write(0x03D4, 15);
	p->Write(0x03D5, second);
}

void Console::WriteChar(char chr, Color::Color color, BackColor::BackColor backColor)
{
	unsigned short* pChar;

	if (backColor == BackColor::Default)
		backColor = defaultBackColor;
	if (color == Color::Default)
		color = defaultColor;
	
	pChar = frameBuffer + (y * 80 + x);
	switch (chr)
	{
		case '\n':
			x = 0;
			y++;
			break;
		default:
			x++;
			*pChar = ((unsigned char)chr | color | backColor);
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

void Console::ClearScreen(BackColor::BackColor backColor)
{
	if (backColor == BackColor::Default)
		backColor = defaultBackColor;

	unsigned short filler = (backColor | (unsigned short)' ');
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
	defaultColor = Color::White;
	defaultBackColor = BackColor::Black;
	type = CONSOLE;
	ClearScreen();
}

void Console::SetDefaultBackColor(BackColor::BackColor backColor)
{
	defaultBackColor = backColor;
}

void Console::SetDefaultColor(Color::Color color)
{
	defaultColor = color;
}

void Console::Write(unsigned char* text, Color::Color color, BackColor::BackColor backColor)
{
	for (int i = 0; ; i++)
	{
		if (text[i])
			WriteChar(text[i], color, backColor);
		else
			return;
	}
}

void Console::WriteLine(unsigned char* text, Color::Color color, BackColor::BackColor backColor)
{
	for (int i = 0; ; i++)
	{
		if (text[i])
			WriteChar(text[i], color, backColor);
		else
		{
			WriteChar('\n', color, backColor);
			return;
		}
	}
}

void Console::Write(char* text, Color::Color color, BackColor::BackColor backColor)
{
	for (int i = 0; ; i++)
	{
		if (text[i])
			WriteChar(text[i], color, backColor);
		else
			return;
	}
}

void Console::WriteLine(char* text, Color::Color color, BackColor::BackColor backColor)
{
	for (int i = 0; ; i++)
	{
		if (text[i])
			WriteChar(text[i], color, backColor);
		else
		{
			WriteChar('\n', color, backColor);
			return;
		}
	}
}
