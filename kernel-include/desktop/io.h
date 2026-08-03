/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   I/O manager
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <desktop/object.h>
#include <desktop/runtime.h>
#include <memory>
#include <vector>

namespace desktop::kernel {
class Driver;

typedef boost::intrusive_ptr<Driver> DriverRef;

class Driver : public Object {
public:
  Driver(const std::string &name, const void *address = nullptr);
  void addDevice(ObjectRef device);
  static DriverRef load(const std::string &name, const void *address = nullptr);
  void unload();

private:
  enum class State { kUninitialized, kReserved, kInitCalled, kInitialized };

  void initialize();

  void (*addDevice_)(ObjectRef);
  std::shared_ptr<ElfExecutable> elf_;
  std::vector<ElfW(Phdr)> phdrs_;
  size_t size_;
  State state_;
  void (*unload_)();
};

Export uint8_t readPort8(uint16_t port);
Export uint16_t readPort16(uint16_t port);
Export uint32_t readPort32(uint16_t port);
Export void startDevice(const std::string &acpiId, ObjectRef device);
Export void startDevice(uint16_t vendorId, uint16_t deviceId, uint8_t classCode, uint8_t subclass,
                        uint8_t revisionId, uint8_t progIf, ObjectRef device);

Export void writePort8(uint16_t port, uint8_t val);
Export void writePort16(uint16_t port, uint16_t val);
Export void writePort32(uint16_t port, uint32_t val);

/*    class DriverDatabase
    {
    public:
        static void FindMatchingDriver(Device::Info& info);

        static void NotifyDrivers(DeviceRAII device);
        static void ParseConfiguration(const char* configuration);

    private:
        static json::Object* bootDrivers_;
    };
-
-    class Power
-    {
-    public:
-        ///
-        /// \brief Power off the computer.
-        ///
-        /// \return Does not return.
-        ///
-        static void Shutdown();
-    };
-}*/
} // namespace desktop::kernel
