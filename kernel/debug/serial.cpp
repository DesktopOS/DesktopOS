/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel serial debug support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/debug.h>

namespace Desktop
{

#ifdef DBG

    static void SerialWrite(char c)
    {
        // Wait for port to be ready.
        while (!(Kernel::ReadPort8(0x3f8 + 5) & 0x20))
            ;

        Kernel::WritePort8(0x3f8, c);
    }

    Export void DebugPrintf(const char *filename, int line, const char *text, ...)
    {
        char message[256];
        snprintf(message, countof(message), "%s <%d>: ", filename, line);

        {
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
    }

#else // DBG

    void DebugPrintf(const char *filename, int line, const char *text, ...)
    {
    }

#endif
}
