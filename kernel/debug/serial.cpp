/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright (C) 2003-2009 Andrew Harper
 *
 * Serial debugging
 * Desktop Core Component
 ****************************************/

#include <debug.h>
#include <kernel.h>
#include <io.h>
#include <stdarg.h>
#include <stdio.h>

#ifdef KDEBUG
using namespace Kernel;

#define PORT 0x3f8   /* COM1 */

int is_transmit_empty() {
	return IoReadPort(PORT + 5) & 0x20;
}

void write_serial(char a) {
	while (is_transmit_empty() == 0);

	IoWritePort(PORT,a);
}

void Kernel::kpDebugInit()
{
	IoWritePort(PORT + 1, 0x00);    // Disable all interrupts
	IoWritePort(PORT + 3, 0x80);    // Enable DLAB (set baud rate divisor)
	IoWritePort(PORT + 0, 0x01);    // Set divisor to 3 (lo byte) 38400 baud
	IoWritePort(PORT + 1, 0x00);    //                  (hi byte)
	IoWritePort(PORT + 3, 0x03);    // 8 bits, no parity, one stop bit
	IoWritePort(PORT + 2, 0xC7);    // Enable FIFO, clear them, with 14-byte threshold
	IoWritePort(PORT + 4, 0x0B);    // IRQs enabled, RTS/DSR set
	DbgPrintf("Kernel serial debugging initialized");
}

void Kernel::kpDebugPrintf(const char* filename, int line, const char* text, ...)
{
	bool intr = GetInterruptStatus();
	SetInterruptStatus(false);
	char s[256];
	sprintf(s, "%s <%d>: ", filename, line);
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
	SetInterruptStatus(intr);
}
#endif
