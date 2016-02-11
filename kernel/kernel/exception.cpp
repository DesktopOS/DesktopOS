/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Exception support
*   Muon Kernel Core Component
**********************************************************/
#include <private/kernel.h>

namespace Muon::Kernel {


void DivideErrorHandler(TrapFrame *frame)
{
    Panic("Divide error", frame);
}


void TerminateHandler()
{
    static int tried_throw = 0;
    try
    {
        if (!tried_throw++)
        {
            throw;
        }
    }
    catch (const std::exception& e)
    {
        Panic(e.what());
    }

    Panic("An unexpected exception has occurred");
}
}
