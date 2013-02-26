/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Driver I/O request
*   Desktop Kernel Core Component
**********************************************************/
#include <io.h>
using namespace Kernel;


void* IoRequest::ControlNext(unsigned operation, long long value, void* buffer, int flags)
{
    // Search the device stack for a driver that handles this request.
    while (++DeviceIterator != PrimaryDevice->m_stack.end())
    {
        DeviceRAII current = *DeviceIterator;

        if (current->m_driver->m_deviceControl)
        {
            CurrentDevice = current;
            Context = current->m_context;
            return current->m_driver->m_deviceControl(*this, operation, value, buffer);
        }
    }

    if (flags & Flags::Required)
    {
        throw NotImplementedException();
    }

    return nullptr;
}