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
using namespace Kernel::Io;

Console* Kernel::Console::CurrentConsole;

void Console::SetCursorPosition(unsigned short x, unsigned short y)
{
	Port con(consolePort);
	Port con2(consolePort + 1);

	this->x = x;
	this->y = y;
	cursorOffset = y * 80 + x;

	unsigned char first = cursorOffset >> 8;
	unsigned char second = cursorOffset;

	con.Write(14);
	con2.Write(first);
	con.Write(15);
	con2.Write(second);
}

void Console::WriteChar(char chr, Color::Color color, BackColor::BackColor backColor)
{
	unsigned short* pChar;

	if (backColor == BackColor::Default)
		backColor = defaultBackColor;
	if (color == Color::Default)
		color = defaultColor;
	
	pChar = frameBuffer + cursorOffset;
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

Console::Console()
{
	x = 0;
	y = 0;
	frameBuffer = (unsigned short*)0xC00B8000;
	cursorOffset = 0;
	consolePort = 0x03D4;
	CurrentConsole = this;
	defaultColor = Color::White;
	defaultBackColor = BackColor::Black;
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

void Console::Write(unsigned text, Color::Color color, BackColor::BackColor backColor)
{
	char buf[64];
	Runtime::ToString(text, buf);
	Write(buf);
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

void Console::WriteLine(unsigned text, Color::Color color, BackColor::BackColor backColor)
{
	char buf[64];
	Runtime::ToString(text, buf);
	WriteLine(buf);
}
