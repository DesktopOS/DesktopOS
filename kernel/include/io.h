/****************************************
* Desktop Operating System
* Version 1.0 Alpha
* Copyright (C) 2003-2005 Andrew Harper
* 
* Input/output subsystem
* Desktop Core Component
****************************************/

#ifndef IO_H_131A37A
#define IO_H_131A37A

#include <ob.h>
#define DEVICE_REGISTER_DRIVER 0
#define DEVICE_UNREGISTER_DRIVER -1

namespace Kernel
{
	namespace Color
	{
		enum Color
		{
			Black = 0,
			Blue = 0x0100,
			Green = 0x0200,
			Cyan = 0x0300,
			Red = 0x0400,
			Magenta = 0x0500,
			Brown = 0x0600,
			White = 0x0700,
			Grey = 0x0800,
			LightBlue = 0x0900,
			LightGreen = 0x0A00,
			LightCyan = 0x0B00,
			LightRed = 0x0C00,
			LightMagenta = 0x0D00,
			Yellow = 0x0E00,
			BrightWhite = 0x0F00,
			Default = 0xFFFF
		};
	}

	namespace BackColor
	{
		enum BackColor
		{
			Black = 0,
			Blue = 0x1000,
			Green = 0x2000,
			Cyan = 0x3000,
			Red = 0x4000,
			Magenta = 0x5000,
			Brown = 0x6000,
			White = 0x7000,
			Grey = 0x8000,
			LightBlue = 0x9000,
			LightGreen = 0xA000,
			LightCyan = 0xB000,
			LightRed = 0xC000,
			LightMagenta = 0xD000,
			Yellow = 0xE000,
			BrightWhite = 0xF000,
			Default = 0xFFFF
		};
	}
	
	/*class Device : Object
	{
	public:
		static void GetObjectHandler(ObjectHandler handler);
	private:
		static void open(int id);
		static int control(int id, int request, unsigned int param1 = 0, unsigned int param2 = 0, unsigned int param3 = 0, int (*param4)(int, int, unsigned, unsigned, unsigned) = 0);
		static int defaultHandler(int id, int request, unsigned int param1, unsigned int param2, unsigned int param3);
	};*/

	class Console
	{
	public:
		Console();
		void ClearScreen(BackColor::BackColor backColor = BackColor::Default);
		void SetCursorPosition(unsigned short x, unsigned short y);
		void Write(char* text, Color::Color color = Color::Default, BackColor::BackColor backColor = BackColor::Default);
		void Write(unsigned int text, Color::Color color = Color::Default, BackColor::BackColor backColor = BackColor::Default);
		void WriteLine(char* text, Color::Color color = Color::Default, BackColor::BackColor backColor = BackColor::Default);
		void WriteLine(unsigned int text, Color::Color color = Color::Default, BackColor::BackColor backColor = BackColor::Default);
		void WriteChar(char chr, Color::Color color = Color::Default, BackColor::BackColor backColor = BackColor::Default);
		void SetDefaultColor(Color::Color color);
		void SetDefaultBackColor(BackColor::BackColor backColor);
		static Console* CurrentConsole;
	private:
		unsigned short* frameBuffer;
		unsigned short x;
		unsigned short y;
		unsigned short cursorOffset;
		unsigned short consolePort;
		Color::Color defaultColor;
		BackColor::BackColor defaultBackColor;
	};
	
	class Port
	{
	public:
		Port(unsigned char port);
		void Write(unsigned char val);
		unsigned char Read();
		void SetPort(unsigned char port);
	private:
		unsigned char port;
	};

	namespace Io
	{
		void WaitPort();
	}
}

#endif
