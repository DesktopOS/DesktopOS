/****************************************
* Desktop Operating System
* Version 1.0 Pre-alpha
* Copyright (C) 1996-2003 Andrew Harper
* 
* Console driver
* Desktop Core Component
****************************************/

#include "io.h"
using namespace Kernel;

Console* Kernel::Console::CurrentConsole;

void Console::SetCursorPosition(unsigned short x, unsigned short y)
{
	IO io;

	this->x = x;
	this->y = y;
	cursorOffset = y * 80 + x;

	unsigned char first = cursorOffset & 0xFF;
	unsigned char second = (cursorOffset >> 8) & 0xFF;

	io.WritePort(consolePort, 0x0F);
	io.WritePort(consolePort + 1, first);
	io.WritePort(consolePort, 0x0E);
	io.WritePort(consolePort + 1, second);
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
	frameBuffer = (unsigned short*)0x000B8000;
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

void Console::Write(Integer text, Color::Color color, BackColor::BackColor backColor)
{
	Write(text.GetNumber(), color, backColor);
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

void Console::WriteLine(Integer text, Color::Color color, BackColor::BackColor backColor)
{
	WriteLine(text.GetNumber(), color, backColor);
}
