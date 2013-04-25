/**********************************************************
*   Desktop Operating System
*   Copyright (C) Andrew Harper
*
*   Driver database
*   Desktop Kernel Core Component
**********************************************************/
#include <io.h>
#include <json/elements.h>
#include <json/reader.h>
using namespace Kernel;

json::Object* DriverDatabase::m_bootDrivers;


void DriverDatabase::FindMatchingDriver(Device::Info& info)
{
    const json::Array& matches = (*m_bootDrivers)["Match"];
    for (auto it = matches.Begin(); it != matches.End(); ++it)
    {
        const json::Object& element = *it;

        if (info.FullId.size())
        {
            try
            {
                const json::String& fullId = element["FullId"];
                if (fullId == info.FullId)
                {
                    const json::String& name = element["Name"];
                    info.Driver = Open<Driver>("/System/Drivers/" + name.Value());
                    DbgPrintf("Matched '%s' with fullId '%s'", name.Value().c_str(), info.FullId.c_str());
                    return;
                }
            }
            catch (json::Exception)
            {
                continue;
            }
        }
        else if (info.ClassCode)
        {
            try
            {
                int classCode, subclass;

                {
                    ///
                    /// \todo Remove DisabledInterruptsRegion when the kernel supports saving
                    /// floating-point register state.
                    ///
                    DisabledInterruptsRegion dir;
                    const json::Number& classCodeNumber = element["ClassCode"];
                    const json::Number& subclassNumber = element["Subclass"];
                    classCode = static_cast<int>(classCodeNumber);
                    subclass = static_cast<int>(subclassNumber);
                }

                if ((classCode == info.ClassCode) && (subclass == info.Subclass))
                {
                    const json::String& name = element["Name"];
                    info.Driver = Open<Driver>("/System/Drivers/" + name.Value());
                    DbgPrintf("Matched '%s' with class %d, subclass %d", name.Value().c_str(), info.ClassCode, info.Subclass);
                    return;
                }
            }
            catch (json::Exception)
            {
                continue;
            }
        }
        else
        {
            // No matches will be found.
            return;
        }
    }
}

void DriverDatabase::NotifyDrivers(DeviceRAII device)
{
    const Device::Info& info = device->m_info;
    const json::Array& matches = (*m_bootDrivers)["Notify"];

    for (auto it = matches.Begin(); it != matches.End(); ++it)
    {
        const json::Object& element = *it;

        if (info.FullId.size())
        {
            try
            {
                const json::String& fullId = element["FullId"];
                if (fullId == info.FullId)
                {
                    const json::String& name = element["Name"];

                    auto driver = Open<Driver>("/System/Drivers/" + name.Value());
                    if (driver->m_notify)
                    {
                        driver->m_notify(device);
                        DbgPrintf("Notified '%s' for device '%s'", name.Value().c_str(), device->GetPath().c_str());
                    }
                }
            }
            catch (json::Exception)
            {
                continue;
            }
        }
        else if (info.ClassCode)
        {
            try
            {
                int classCode, subclass;

                {
                    ///
                    /// \todo Remove DisabledInterruptsRegion when the kernel supports saving
                    /// floating-point register state.
                    ///
                    DisabledInterruptsRegion dir;
                    const json::Number& classCodeNumber = element["ClassCode"];
                    const json::Number& subclassNumber = element["Subclass"];
                    classCode = static_cast<int>(classCodeNumber);
                    subclass = static_cast<int>(subclassNumber);
                }

                if ((classCode == info.ClassCode) && (subclass == info.Subclass))
                {
                    const json::String& name = element["Name"];
                    
                    auto driver = Open<Driver>("/System/Drivers/" + name.Value());
                    if (driver->m_notify)
                    {
                        driver->m_notify(device);
                        DbgPrintf("Notified '%s' for device '%s'", name.Value().c_str(), device->GetPath().c_str());
                    }
                }
            }
            catch (json::Exception)
            {
                continue;
            }
        }
        else
        {
            // No matches will be found.
            return;
        }
    }
}

void DriverDatabase::ParseConfiguration(const char* configuration)
{
    m_bootDrivers = new json::Object();
    std::istringstream text(configuration);
    json::Reader::Read(*m_bootDrivers, text);
}