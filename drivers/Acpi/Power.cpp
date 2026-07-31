/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Acpi driver
 *   Desktop Core Driver
 **********************************************************/
#include "AcpiDesktop.h"

namespace Desktop::Drivers
{

    Power::Power()
        : Object("/System/Devices/Acpi/Power", InternalFlags::Persistent)
    {
        InitializationComplete();
    }

    void Power::SetAttribute(const std::string &name,
                             const void *buffer,
                             size_t length,
                             AttributeFlags flags)
    {
        auto attr = ParseAttributeName(name);
        if (attr.first != AttributeNamespace::Device)
        {
            Object::SetAttribute(name, buffer, length, flags);
        }

        if (attr.second == "Shutdown")
        {
            DbgPrintf("Shutting down");
            asm volatile("cli");
            AcpiEnterSleepStatePrep(5);
            AcpiEnterSleepState(5);
        }
        else
        {
            throw NotFoundException();
        }
    }
}
