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

extern "C" void FloppyDone();

namespace Kernel
{	
	class Device : public Object
	{
	public:
		Device(char*);
		virtual Status Control(int, unsigned param1 = 0, unsigned param2 = 0, unsigned param3 = 0, unsigned param4 = 0);
	};

	class Port : public Device
	{
	public:
		Port(char*);
		void Write(unsigned short, unsigned char val);
		unsigned char Read(unsigned short);
		void Wait();
	};

	class Floppy : public Device
	{
	public:
		Floppy(char*);
		void Reset();
		bool Wait(bool);
		int Get();
		void Send(int);
		bool Seek(int);
		void MotorOn();
		void MotorOff();
		void Recalibrate();
		static void TimerHandler();
		bool Read(int block, unsigned char* buffer);
		bool Write(int block, unsigned char* buffer);
		void DMAtransfer(int channel, long physaddr, int length, bool read);
		void BlockToHTS(int block, int* head, int* track, int* sector);
	private:
		bool dchange;
		bool ReadWrite(int block, unsigned char* buffer, bool read);
		unsigned char statsz;
		unsigned char sr0;
		unsigned char fdc_track;
		void* dma;
		unsigned char status[7];
		typedef struct DmaChannel {
			unsigned char page;
			unsigned char offset;
			unsigned char length;
			} DmaChannel;
	};

	class Console : public Device
	{
	public:
		Console(char*);
		Status Write(char* text);
		void ClearScreen();
		void SetCursorPosition(unsigned short x, unsigned short y);
		void WriteChar(char chr);
		Status SetColor(Color color);
		Status SetBackgroundColor(Color backColor);
		Status WriteAtPosition(char* text, int x, int y);
		Status Control(int, unsigned param1 = 0, unsigned param2 = 0, unsigned param3 = 0, unsigned param4 = 0);
	private:
		unsigned short x;
		unsigned short y;
		unsigned short* frameBuffer;
		Color defaultColor;
		Color defaultBackColor;
	};

	namespace Io
	{
		Status Control(unsigned, int, unsigned, unsigned, unsigned, unsigned);
	}
}

#endif
