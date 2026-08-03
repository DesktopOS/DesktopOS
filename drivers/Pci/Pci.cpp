/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   PCI bus driver
 *   Desktop Core Driver
 **********************************************************/
#include <cstdint>
#include <cstdio>
#include <desktop/debug.h>
#include <desktop/io.h>
#include <desktop/object.h>
#include <desktop/types.h>
using namespace desktop::kernel;

namespace desktop::drivers {

class Pci : public Object {
public:
  Pci(const std::string &path, uint8_t bus, uint8_t device, uint8_t function, uint16_t vendorId,
      uint16_t deviceId);

  size_t getAttribute(const std::string &name, void *buffer, size_t length) override;
  std::vector<std::string> getAttributeList() override;

private:
  uint8_t bus_;
  uint8_t classCode_;
  uint8_t device_;
  uint16_t deviceId_;
  uint8_t function_;
  uint8_t progIf_;
  uint8_t revisionId_;
  uint8_t subclass_;
  uint16_t vendorId_;
};

static uint32_t readRegister(uint8_t bus, uint8_t device, uint8_t function, uint8_t reg) {
  uint32_t address = 0x80000000 | (bus << 16) | (((device << 3) | function) << 8) | (reg & 0xfc);
  writePort32(0xcf8, address);
  return readPort32(0xcfc);
}

static void writeRegister(uint8_t bus, uint8_t device, uint8_t function, uint8_t reg,
                          uint32_t value) {
  uint32_t address = 0x80000000 | (bus << 16) | (((device << 3) | function) << 8) | (reg & 0xfc);
  writePort32(0xcf8, address);
  writePort32(0xcfc, value);
}

Pci::Pci(const std::string &path, uint8_t bus, uint8_t device, uint8_t function, uint16_t vendorId,
         uint16_t deviceId)
    : Object(path, InternalFlags::kDirectory | InternalFlags::kPersistent), bus_(bus),
      device_(device), deviceId_(deviceId), function_(function), vendorId_(vendorId) {
  auto data = readRegister(bus, device, function, 8);
  revisionId_ = data;
  progIf_ = data >> 8;
  subclass_ = data >> 16;
  classCode_ = data >> 24;

  data = readRegister(bus, device, function, 0x3c);
  data = (data & 0xffffff00) | 0xfe;
  writeRegister(bus, device, function, 0x3c, data);

  initializationComplete();
  startDevice(vendorId, deviceId, classCode_, subclass_, revisionId_, progIf_, makeShared());
}

size_t Pci::getAttribute(const std::string &name, void *buffer, size_t length) {
  auto attr = parseAttributeName(name);
  if (attr.first != AttributeNamespace::kDevice) {
    return Object::getAttribute(name, buffer, length);
  }

  if (attr.second == "BAR0") {
    if (length >= sizeof(uint32_t)) {
      *reinterpret_cast<uint32_t *>(buffer) = readRegister(bus_, device_, function_, 0x10);
    }

    return sizeof(uint32_t);
  }

  throw NotFoundException();
}

std::vector<std::string> Pci::getAttributeList() {
  std::vector<std::string> list;
  list.push_back("Device.BAR0");
  return Object::getAttributeList(list);
}

extern "C" Export void addDevice(ObjectRef parent) {
  for (uint8_t bus = 0; bus < 255; ++bus) {
    for (uint8_t device = 0; device < 32; ++device) {
      for (uint8_t function = 0; function < 8; ++function) {
        auto data = readRegister(bus, device, function, 0);
        uint16_t deviceId = data >> 16;
        uint16_t vendorId = data;

        if (vendorId != 0xffff) {
          char name[9];
          snprintf(name, sizeof(name), "%02x:%02x.%x", bus, device, function);
          new Pci(parent->getPath() + '/' + name, bus, device, function, vendorId, deviceId);
        }
      }
    }
  }
}

extern "C" Export void initializeDriver(DriverRef driver) {
  Object::create("/System/Devices/Acpi", Object::CreateFlags::kDirectory);
}
} // namespace desktop::drivers
