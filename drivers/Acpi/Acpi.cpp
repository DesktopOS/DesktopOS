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

#if 0
void* Acpi::Control(IoRequest& request, unsigned operation, long long value, void* buffer)
{
    auto control = static_cast<PowerControl>(operation);
    switch (control)
    {
    case PowerControl::BatteryInfo:
        {
            ACPI_BUFFER buffer;
            buffer.Length = ACPI_ALLOCATE_BUFFER;
            char path[] = "\\_SB_.BAT1._BST";
            THROW_ON_FAILURE(AcpiEvaluateObject(0, path, nullptr, &buffer));

            auto package = reinterpret_cast<ACPI_OBJECT*>(buffer.Pointer);
            auto info = package->Package.Elements;

            DbgPrintf("state %x - rate %x - remain %x - volt %x", info[0].Integer.Value, info[1].Integer.Value, info[2].Integer.Value, info[3].Integer.Value);

            AcpiOsFree(buffer.Pointer);
            break;
        }
    }

    return nullptr;
}
#endif

    static ACPI_STATUS DeviceCallback(ACPI_HANDLE ObjHandle,
                                      UINT32 Level,
                                      void *Context,
                                      void **ReturnValue)
    {
        ACPI_DEVICE_INFO *info;
        THROW_ON_FAILURE(AcpiGetObjectInfo(ObjHandle, &info));

        if (info->Valid & ACPI_VALID_HID)
        {
            ACPI_BUFFER buffer;
            buffer.Length = ACPI_ALLOCATE_BUFFER;
            THROW_ON_FAILURE(AcpiGetName(ObjHandle, ACPI_FULL_PATHNAME, &buffer));

            new Device(reinterpret_cast<char *>(buffer.Pointer) + 1, info);
            AcpiOsFree(buffer.Pointer);
        }

        ACPI_FREE(info);
        return AE_OK;
    }

    void FinalInitialization()
    {
        static bool complete = false;

        if (complete)
        {
            return;
        }

        complete = true;
        DbgPrintf("Enabling ACPI subsystem");
        THROW_ON_FAILURE(AcpiEnableSubsystem(ACPI_FULL_INITIALIZATION));

        DbgPrintf("Initializing ACPI objects");
        THROW_ON_FAILURE(AcpiInitializeObjects(ACPI_FULL_INITIALIZATION));

        //
        // Enable APIC mode.
        //
        ACPI_OBJECT_LIST params;
        ACPI_OBJECT obj;
        params.Count = 1;
        params.Pointer = &obj;
        obj.Type = ACPI_TYPE_INTEGER;
        obj.Integer.Value = 1;
        char path[] = "\\_PIC";
        ACPI_STATUS status = AcpiEvaluateObject(NULL, path, &params, NULL);
        if (status != AE_NOT_FOUND)
        {
            THROW_ON_FAILURE(status);
        }

        //
        // Create power device.
        //
        new Power();

        //
        // Enumerate devices and initialize each one.
        //
        THROW_ON_FAILURE(AcpiGetDevices(nullptr, &DeviceCallback, nullptr, nullptr));
    }

    extern "C" Export void InitializeDriver(DriverRef driver)
    {
        DbgPrintf("Initializing ACPI subsystem");
        THROW_ON_FAILURE(AcpiInitializeSubsystem());

        DbgPrintf("Initializing ACPI tables");
        THROW_ON_FAILURE(AcpiInitializeTables(nullptr, 0, true));

        DbgPrintf("Loading ACPI tables");
        THROW_ON_FAILURE(AcpiLoadTables());

        auto acpiDir = Object::Create("/System/Devices/Acpi", Object::CreateFlags::Directory);

        bool facs = false;
        ACPI_TABLE_HEADER *header;
        uint32_t i = 0;
        while (AcpiGetTableByIndex(i++, &header) == AE_OK)
        {
            if (!strncmp(ACPI_SIG_RSDP, header->Signature, 8))
            {
                DbgPrintf("ACPI table: 'RSDP'");
                new Rsdp(reinterpret_cast<const ACPI_TABLE_RSDP *>(header));
            }
            else if (!strncmp(ACPI_SIG_FACS, header->Signature, 4))
            {
                DbgPrintf("ACPI table: 'FACS'");

                //
                // ACPI may contain two FACS tables. Use the first one.
                //
                if (!facs)
                {
                    new Facs(reinterpret_cast<const ACPI_TABLE_FACS *>(header));
                    facs = true;
                }
            }
            else
            {
                char name[5] = {};
                strncpy(name, header->Signature, 4);
                DbgPrintf("ACPI table: '%s'", name);
                new Table(name, header);
            }
        }
    }
}
