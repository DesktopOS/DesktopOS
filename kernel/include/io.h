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

#define	RAW3_LEFT_CTRL		0x11
#define	RAW3_LEFT_SHIFT		0x12
#define	RAW3_CAPS_LOCK		0x14
#define	RAW3_LEFT_ALT		0x19
#define	RAW3_RIGHT_ALT		0x39
#define	RAW3_RIGHT_CTRL		0x58
#define	RAW3_RIGHT_SHIFT	0x59
#define	RAW3_SCROLL_LOCK	0x5F
#define	RAW3_NUM_LOCK		0x76
#define	RAW3_DEL		0x64
#define	KEY_F1		0x80
#define	KEY_F2		(KEY_F1 + 1)
#define	KEY_F3		(KEY_F2 + 1)
#define	KEY_F4		(KEY_F3 + 1)
#define	KEY_F5		(KEY_F4 + 1)
#define	KEY_F6		(KEY_F5 + 1)
#define	KEY_F7		(KEY_F6 + 1)
#define	KEY_F8		(KEY_F7 + 1)
#define	KEY_F9		(KEY_F8 + 1)
#define	KEY_F10		(KEY_F9 + 1)
#define	KEY_F11		(KEY_F10 + 1)
#define	KEY_F12		(KEY_F11 + 1)
/* cursor keys */
#define	KEY_INS		0x90
#define	KEY_DEL		(KEY_INS + 1)
#define	KEY_HOME	(KEY_DEL + 1)
#define	KEY_END		(KEY_HOME + 1)
#define	KEY_PGUP	(KEY_END + 1)
#define	KEY_PGDN	(KEY_PGUP + 1)
#define	KEY_LFT		(KEY_PGDN + 1)
#define	KEY_UP		(KEY_LFT + 1)
#define	KEY_DN		(KEY_UP + 1)
#define	KEY_RT		(KEY_DN + 1)
/* print screen/sys rq and pause/break */
#define	KEY_PRNT	(KEY_RT + 1)
#define	KEY_PAUSE	(KEY_PRNT + 1)
/* these return a value but they could also act as additional meta keys */
#define	KEY_LWIN	(KEY_PAUSE + 1)
#define	KEY_RWIN	(KEY_LWIN + 1)
#define	KEY_MENU	(KEY_RWIN + 1)

/* "meta bits"
0x0100 is reserved for non-ASCII keys, so start with 0x200 */
#define	KBD_META_ALT	0x0200	/* Alt is pressed */
#define	KBD_META_CTRL	0x0400	/* Ctrl is pressed */
#define	KBD_META_SHIFT	0x0800	/* Shift is pressed */
#define	KBD_META_ANY	(KBD_META_ALT | KBD_META_CTRL | KBD_META_SHIFT)
#define	KBD_META_CAPS	0x1000	/* CapsLock is on */
#define	KBD_META_NUM	0x2000	/* NumLock is on */
#define	KBD_META_SCRL	0x4000	/* ScrollLock is on */

extern "C" void FloppyDone();
extern "C" void KeyboardInterruptHandler();

namespace Kernel
{
	typedef struct
	{
		unsigned short low_offset;
		unsigned short selector;
		unsigned short settings;
		unsigned short high_offset;
	} __attribute__ ((packed)) InterruptRequest;

	typedef struct
	{
		unsigned short limit;
		InterruptRequest *base;
	} __attribute__ ((packed)) InterruptTable;

	class Device : public Object
	{
	public:
		Device(char*);
		virtual Status Control(int, unsigned param1 = 0, unsigned param2 = 0, unsigned param3 = 0, unsigned param4 = 0);
	};

	class Driver : public Object
	{
	public:
		Driver(char* name);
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

	class Keyboard : public Device
	{
	public:
		Keyboard(char*);
		Status Read(unsigned char* buffer, int start, int length);
		static int ScancodeToChar(unsigned code);
		static void SetLights(bool num, bool caps, bool scrl);
		static void InitializeDriver();
		static void WritePort(unsigned adr, unsigned data);
		int ReadPort();
		int WritePortAndWait(unsigned val);
		Status Control(int, unsigned param1 = 0, unsigned param2 = 0, unsigned param3 = 0, unsigned param4 = 0);
	
		static Queue* queue;
		static Port* port;
		static Device* console;
		static bool caps;
		static bool escaped;
		static bool num;
		static bool scrl;
		static bool shift;
	};

	enum Ring
	{
		Ring0 = 0x8E00, Ring3 = 0xEE00, NotPresent = 0xE00
	};

	namespace Io
	{
		extern "C"
		{
			Status AddDriver(void(*address)());
			void AddInterrupt(int number, void (*handler)(), Ring ring);
			Status Control(unsigned, int, unsigned, unsigned, unsigned, unsigned);
			void DisableInterrupts();
			void EnableInterrupts();
			void LoadInterruptTable();
			void InitializeInterrupts();
		}
	}
}

#endif
