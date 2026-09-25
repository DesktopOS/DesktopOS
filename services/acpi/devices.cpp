/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ACPI device enumeration
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <base/log.h>
#include <limits>
#include <string>

namespace desktop::acpi {
namespace {

// One resource from a device's _CRS.
//
// Only memory windows, I/O port ranges and interrupts, which can be granted to a driver; other
// resources are dropped rather than published as if they could be. Ports are included because
// ioPortsGrant can grant them (see common-include/base/system/ioport.h), and legacy PC devices such
// as the PS/2 controller are reachable no other way.
ACPI_STATUS readResource(ACPI_RESOURCE *resource, void *context) {
  auto &device = *static_cast<Device *>(context);

  auto address = [&](uint64_t start, uint64_t length) {
    if (length) {
      device.registers.push_back({.address = start, .size = length});
    }
  };

  // Ports beyond x86's 16-bit I/O space cannot be meant, so a range that does not fit is dropped
  // rather than truncated into one naming other hardware.
  auto ports = [&](uint64_t start, uint64_t length) {
    if (length && (start + length <= 0x10000)) {
      device.ports.push_back(
          {.base = static_cast<uint32_t>(start), .count = static_cast<uint32_t>(length)});
    }
  };

  // Trigger mode and polarity use ACPI's encoding: ACPI_LEVEL_SENSITIVE is zero and
  // ACPI_EDGE_SENSITIVE is one, the opposite of every other encoding in this tree.
  //
  // Only the first interrupt of the first descriptor is kept. A device naming several is listing
  // lines it could be configured onto, and there is one handle to hand over.
  auto interrupt = [&](uint32_t number, UINT8 triggering, UINT8 polarity, bool isaNumbering) {
    if (device.interrupt.present) {
      return;
    }

    uint32_t flags = 0;
    if (triggering == ACPI_LEVEL_SENSITIVE) {
      flags |= kInterruptLevel;
    }

    if (polarity == ACPI_ACTIVE_LOW) {
      flags |= kInterruptActiveLow;
    }

    // An IRQ descriptor names an ISA interrupt and an extended one a global system interrupt. They
    // match only for lines without a MADT override; where there is one, the firmware remapped the
    // line, and publishing the original number would give a driver a line nothing raises.
    if (isaNumbering) {
      interruptOverride(number, number, flags);
    }

    device.interrupt = {.number = number, .flags = flags, .present = true};
  };

  switch (resource->Type) {
  // Both encodings of a fixed port range: the first declares a decode width, the second is the
  // 10-bit ISA form. QEMU's namespace uses the first throughout.
  case ACPI_RESOURCE_TYPE_IO:
    ports(resource->Data.Io.Minimum, resource->Data.Io.AddressLength);
    break;

  case ACPI_RESOURCE_TYPE_FIXED_IO:
    ports(resource->Data.FixedIo.Address, resource->Data.FixedIo.AddressLength);
    break;

  case ACPI_RESOURCE_TYPE_FIXED_MEMORY32:
    address(resource->Data.FixedMemory32.Address, resource->Data.FixedMemory32.AddressLength);
    break;

  case ACPI_RESOURCE_TYPE_MEMORY32:
    address(resource->Data.Memory32.Minimum, resource->Data.Memory32.AddressLength);
    break;

  // The three address descriptors are one layout at three widths, each describing memory, I/O or
  // bus numbers depending on a field. Bus-number ranges say which buses a bridge forwards, which is
  // not a grantable resource, so they are dropped.
  case ACPI_RESOURCE_TYPE_ADDRESS16:
    if (resource->Data.Address16.ResourceType == ACPI_MEMORY_RANGE) {
      address(resource->Data.Address16.Address.Minimum,
              resource->Data.Address16.Address.AddressLength);
    } else if (resource->Data.Address16.ResourceType == ACPI_IO_RANGE) {
      ports(resource->Data.Address16.Address.Minimum,
            resource->Data.Address16.Address.AddressLength);
    }

    break;

  case ACPI_RESOURCE_TYPE_ADDRESS32:
    if (resource->Data.Address32.ResourceType == ACPI_MEMORY_RANGE) {
      address(resource->Data.Address32.Address.Minimum,
              resource->Data.Address32.Address.AddressLength);
    } else if (resource->Data.Address32.ResourceType == ACPI_IO_RANGE) {
      ports(resource->Data.Address32.Address.Minimum,
            resource->Data.Address32.Address.AddressLength);
    }

    break;

  case ACPI_RESOURCE_TYPE_ADDRESS64:
    if (resource->Data.Address64.ResourceType == ACPI_MEMORY_RANGE) {
      address(resource->Data.Address64.Address.Minimum,
              resource->Data.Address64.Address.AddressLength);
    } else if (resource->Data.Address64.ResourceType == ACPI_IO_RANGE) {
      ports(resource->Data.Address64.Address.Minimum,
            resource->Data.Address64.Address.AddressLength);
    }

    break;

  case ACPI_RESOURCE_TYPE_IRQ:
    for (UINT8 i = 0; i < resource->Data.Irq.InterruptCount; ++i) {
      interrupt(resource->Data.Irq.Interrupts[i], resource->Data.Irq.Triggering,
                resource->Data.Irq.Polarity, true);
    }

    break;

  case ACPI_RESOURCE_TYPE_EXTENDED_IRQ:
    for (UINT8 i = 0; i < resource->Data.ExtendedIrq.InterruptCount; ++i) {
      interrupt(resource->Data.ExtendedIrq.Interrupts[i], resource->Data.ExtendedIrq.Triggering,
                resource->Data.ExtendedIrq.Polarity, false);
    }

    break;

  default:
    break;
  }

  return AE_OK;
}

// One namespace device.
//
// _HID first, then every _CID, in the specification's order, which is also the order a match should
// use: the hardware ID says what the device is, and compatible IDs say what else can drive it.
//
// A device with neither is skipped. AcpiGetDevices reports every device-type object whether or not
// it has an identifier, and those without one are firmware organizational nodes.
ACPI_STATUS readDevice(ACPI_HANDLE object, UINT32, void *context, void **) {
  auto &found = *static_cast<std::vector<Device> *>(context);

  auto device = describeDevice(object);
  if (device.identifiers.empty()) {
    return AE_OK;
  }

  found.push_back(std::move(device));
  return AE_OK;
}

uint64_t evaluateInteger(ACPI_HANDLE object, const char *name) {
  ACPI_OBJECT value = {};
  ACPI_BUFFER buffer = {sizeof(value), &value};
  auto status = AcpiEvaluateObjectTyped(object, const_cast<char *>(name), nullptr, &buffer,
                                        ACPI_TYPE_INTEGER);
  return ACPI_SUCCESS(status) ? value.Integer.Value : 0;
}
} // namespace

Device describeDevice(void *handle) {
  auto object = static_cast<ACPI_HANDLE>(handle);
  Device device;

  ACPI_DEVICE_INFO *info = nullptr;
  if (ACPI_FAILURE(AcpiGetObjectInfo(object, &info))) {
    return device;
  }

  if (info->Valid & ACPI_VALID_HID) {
    device.identifiers.push_back(std::string("acpi:") + info->HardwareId.String);
  }

  if (info->Valid & ACPI_VALID_CID) {
    for (UINT32 i = 0; i < info->CompatibleIdList.Count; ++i) {
      device.identifiers.push_back(std::string("acpi:") + info->CompatibleIdList.Ids[i].String);
    }
  }

  ACPI_FREE(info);

  if (device.identifiers.empty()) {
    return device;
  }

  // The full path, which is how a reader of the log recognizes the device. Truncated rather than
  // dropped if too long.
  char path[128] = {};
  ACPI_BUFFER buffer = {sizeof(path), path};
  if (ACPI_SUCCESS(AcpiGetName(object, ACPI_FULL_PATHNAME, &buffer))) {
    device.name = path;
  }

  // A device without _CRS is not an error. Many describe themselves entirely through methods and
  // map nothing, and their identifiers are still worth publishing.
  char crs[] = METHOD_NAME__CRS;
  AcpiWalkResources(object, crs, readResource, &device);

  // A PCI host bridge's first register window is its configuration space, matching the virt board's
  // devicetree, which lists it first in the bridge's reg. _CRS describes what the bridge forwards,
  // not how it is programmed, so the window comes from the MCFG and is placed ahead of the _CRS
  // entries.
  //
  // The rule is the same on both machines: a driver claiming a host bridge maps registers[0] and
  // finds configuration space.
  if ((device.identifiers.front() == "acpi:PNP0A03") ||
      (device.identifiers.front() == "acpi:PNP0A08")) {
    auto segment = evaluateInteger(object, METHOD_NAME__SEG);
    auto bus = evaluateInteger(object, METHOD_NAME__BBN);
    if ((segment > std::numeric_limits<uint16_t>::max()) ||
        (bus > std::numeric_limits<uint8_t>::max())) {
      base::logError("%s names PCI segment %llu bus %llu, which cannot be represented.",
                     device.name.c_str(), static_cast<unsigned long long>(segment),
                     static_cast<unsigned long long>(bus));
      return device;
    }

    device.pciSegment = static_cast<uint16_t>(segment);
    device.pciStartBus = static_cast<uint8_t>(bus);
    auto window = configurationWindow(device.pciSegment, device.pciStartBus);
    if (window) {
      device.registers.insert(device.registers.begin(),
                              {.address = window.address, .size = window.size});
    } else {
      base::logError("%s has no MCFG entry; cannot enumerate it.", device.name.c_str());
    }
  }

  return device;
}

std::vector<Device> namespaceDevices() {
  std::vector<Device> found;

  auto status = AcpiGetDevices(nullptr, readDevice, &found, nullptr);
  if (ACPI_FAILURE(status)) {
    base::logError("Walking the ACPI namespace failed: %s", AcpiFormatException(status));
  }

  return found;
}
} // namespace desktop::acpi
