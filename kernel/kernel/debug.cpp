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


///
/// \brief Empty function to be used for setting breakpoints.
///
void Kernel::Breakpoint()
{
}

///
/// \brief Write message to serial port.
///
/// Called by DbgPrintf macro. Not intended to be called explicitly.
///
/// \param filename : Source code filename.
/// \param line     : Line number.
/// \param text     : Message to write.
/// \param ...      : Printf-style varargs.
///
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