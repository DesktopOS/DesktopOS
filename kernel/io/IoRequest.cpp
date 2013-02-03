/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Driver I/O request
*   Desktop Kernel Core Component
**********************************************************/
#include <io.h>
using namespace Kernel;

///
/// \brief Pass a Control request down the device stack.
///
/// \param operation    : Driver-specific operation to perform.
/// \param value        : Driver-specific value.
/// \param buffer       : Driver-specific buffer.
/// \param flags        : Request flags.
///
/// \throw NotImplementedException  : The Required flag is set and no driver
///                                   was available to handle the request.
///
/// \return Driver-specific return value.
///
void* IoRequest::ControlNext(unsigned operation, long long value, void* buffer, int flags)
{
    // Search the device stack for a driver that handles this request.
    while (++DeviceIterator != PrimaryDevice->m_stack.end())
    {
        DeviceRAII current = *DeviceIterator;

        if (current->m_driver->m_control)
        {
            CurrentDevice = current;
            Context = current->m_context;
            return current->m_driver->m_control(this, operation, value, buffer);
        }
    }

    if (flags & Flags::Required)
    {
        throw NotImplementedException();
    }

    return nullptr;
}