/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Driver database
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/io.h>

namespace desktop::kernel {

json::Object *DriverDatabase;

void startDevice(const std::string &hardwareId, ObjectRef device) {
  const json::Array &matches = (*DriverDatabase)["Match"];
  for (auto it = matches.Begin(); it != matches.End(); ++it) {
    const json::Object &element = *it;

    try {
      const json::String &acpiId = element["Acpi"];
      if (acpiId == hardwareId) {
        const json::String &name = element["Name"];
        auto driver = Object::open<Driver>("/System/Drivers/" + name.Value());
        DbgPrintf("Matched driver '%s' for device '%s'", name.Value().c_str(), hardwareId.c_str());
        driver->addDevice(device);
        return;
      }
    } catch (json::Exception) {
    } catch (NotFoundException) {
    }
  }

  DbgPrintf("No driver found for device '%s'", hardwareId.c_str());
}

void startDevice(uint16_t vendorId, uint16_t deviceId, uint8_t classCode, uint8_t subclass,
                 uint8_t revisionId, uint8_t progIf, ObjectRef device) {
  const json::Array &matches = (*DriverDatabase)["Match"];
  for (auto it = matches.Begin(); it != matches.End(); ++it) {
    const json::Object &element = *it;

    try {
      const json::Number &classCodeNumber = element["ClassCode"];
      const json::Number &subclassNumber = element["Subclass"];
      auto dbClassCode = static_cast<int>(classCodeNumber);
      auto dbSubclass = static_cast<int>(subclassNumber);

      if ((classCode == dbClassCode) && (subclass == dbSubclass)) {
        const json::String &name = element["Name"];
        auto driver = Object::open<Driver>("/System/Drivers/" + name.Value());
        DbgPrintf("Matched driver '%s' for device [%04x:%04x] [%02x:%02x:%02x] (rev %x)",
                  name.Value().c_str(), vendorId, deviceId, classCode, subclass, revisionId,
                  progIf);

        driver->addDevice(device);
        return;
      }
    } catch (json::Exception) {
    } catch (NotFoundException) {
    }
  }

  DbgPrintf("No driver found for device [%04x:%04x] [%02x:%02x:%02x] (rev %x)", vendorId, deviceId,
            classCode, subclass, revisionId, progIf);
}

/*
void DriverDatabase::NotifyDrivers(DeviceRAII device)
{
    const Device::Info& info = device->info_;
    const json::Array& matches = (*bootDrivers_)["Notify"];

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

                    auto driver = Object::Open<Driver>("/System/Drivers/" + name.Value());
                    if (driver->notify_)
                    {
                        driver->notify_(device);
                        DbgPrintf("Notified '%s' for device '%s'", name.Value().c_str(),
device->GetPath().c_str());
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

                    auto driver = Object::Open<Driver>("/System/Drivers/" + name.Value());
                    if (driver->notify_)
                    {
                        driver->notify_(device);
                        DbgPrintf("Notified '%s' for device '%s'", name.Value().c_str(),
device->GetPath().c_str());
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
}*/
} // namespace desktop::kernel
