/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright (C) 2003-2011 Andrew Harper
 *
 * Serial debugging
 * Desktop Core Component
 ****************************************/

#include <kernel.h>
#include <io.h>
#include <stdarg.h>
#include <stdio.h>

using namespace Kernel;

#define PORT 0x3f8   /* COM1 */

int is_transmit_empty() {
	return Port::Read8(PORT + 5) & 0x20;
}

void write_serial(char a) {
	while (is_transmit_empty() == 0);

	Port::Write8(PORT,a);
}

void Kernel::DebugInit()
{
#ifdef KDEBUG
	Port::Write8(PORT + 1, 0x00);    // Disable all interrupts
	Port::Write8(PORT + 3, 0x80);    // Enable DLAB (set baud rate divisor)
	Port::Write8(PORT + 0, 0x01);    // Set divisor to 3 (lo byte) 38400 baud
	Port::Write8(PORT + 1, 0x00);    //                  (hi byte)
	Port::Write8(PORT + 3, 0x03);    // 8 bits, no parity, one stop bit
	Port::Write8(PORT + 2, 0xC7);    // Enable FIFO, clear them, with 14-byte threshold
	Port::Write8(PORT + 4, 0x0B);    // IRQs enabled, RTS/DSR set
	DbgPrintf("Kernel serial debugging initialized");
#endif
}

void Kernel::DebugPrintf(const char* filename, int line, const char* text, ...)
{
#ifdef KDEBUG
	char s[256];
	sprintf(s, "%s <%d>: ", filename, line);

	{
		DisabledInterruptsRegion dir;

		for (int i=0; s[i] != 0; i++)
		{
			write_serial(s[i]);
		}

		va_list args;
		va_start(args, text);
		vsprintf(s, text, args);
		va_end(args);

		for (int i=0; s[i] != 0; i++)
		{
			write_serial(s[i]);
		}

		write_serial('\r');
		write_serial('\n');
	}
#endif
}