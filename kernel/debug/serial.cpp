/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Kernel serial debug support
*   Muon Kernel Core Component
**********************************************************/
#include <cstdarg>
#include <cstdio>
#include <internal/debug.h>
#include <internal/kernel.h>
#include <muon/debug.h>

namespace Muon::Kernel {

#ifdef DBG

static void SerialWrite(char c)
{
    // Wait for port to be ready.
    while (!(ReadPort8(0x3f8 + 5) & 0x20));

    WritePort8(0x3f8, c);
}

void DebugInitialize()
{
    WritePort8(0x3f8 + 1, 0x00);    // Disable all interrupts.
    WritePort8(0x3f8 + 3, 0x80);    // Enable DLAB (set baud rate divisor).
    WritePort8(0x3f8 + 0, 0x01);    // Set divisor to 3 (lo byte) 38400 baud.
    WritePort8(0x3f8 + 1, 0x00);    //                  (hi byte)
    WritePort8(0x3f8 + 3, 0x03);    // 8 bits, no parity, one stop bit.
    WritePort8(0x3f8 + 2, 0xC7);    // Enable FIFO, clear them, with 14-byte threshold.
    WritePort8(0x3f8 + 4, 0x0B);    // IRQs enabled, RTS/DSR set.
    DbgPrintf("Kernel serial debugging initialized");
}

void DebugPrintf(const char *filename, int line, const char *text, ...)
{
    char message[256];
    snprintf(message, countof(message), "%s <%d>: ", filename, line);

    {
        DisabledInterruptsRegion dir;

        for (int i = 0; message[i]; i++)
        {
            SerialWrite(message[i]);
        }

        va_list args;
        va_start(args, text);
        vsprintf(message, text, args);
        va_end(args);

        for (int i = 0; message[i]; i++)
        {
            SerialWrite(message[i]);
        }

        SerialWrite('\n');
    }
}

#else // DBG

void DebugInitialize()
{
}

void DebugPrintf(const char *filename, int line, const char *text, ...)
{
}

#endif
}
