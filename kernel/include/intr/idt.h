/****************************************
* Desktop Operating System
* Version 1.0 Pre-alpha
* Copyright (C) 1996-2003 Andrew Harper
* 
* Interrupt Descriptor Table
* Desktop Core Component
****************************************/

#ifndef IDT_H_131A37A
#define IDT_H_131A37A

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

	enum Ring
	{
		Ring0 = 0x8E00, Ring3 = 0xEE00, NotPresent = 0xE00
	};

	class Interrupts
	{
	public:
		Interrupts();
		void AddInterrupt(int number, void (*handler)(), Ring ring);
		void LoadInterruptTable();
		void InitPIC();
		static void EnableInterrupts();
		static void DisableInterrupts();
	private:
		static InterruptTable table;
		static InterruptRequest request[256];
	};
}

#endif
