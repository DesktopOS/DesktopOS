/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Debugging support
*   Desktop Kernel Core Component
**********************************************************/
#include <cstdarg>
#include <kernel.h>
using namespace Kernel;


void Kernel::Breakpoint()
{
}

void Kernel::DebugPrintf(const char* filename, int line, const char* text, ...)
{
#ifdef KDEBUG
    char message[256];
    snprintf(message, COUNTOF(message), "%s <%d>: ", filename, line);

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

        SerialWrite('\r');
        SerialWrite('\n');
    }
#endif
}