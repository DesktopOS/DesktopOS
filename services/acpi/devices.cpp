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

// One resource out of a device's _CRS.
//
// Memory windows, I/O port ranges and interrupts are what a driver can be handed; everything else
// is dropped, a resource nothing can be given being better left out than published as if it could
// be. Ports are carried because ioPortsGrant can hand one over -- see
// common-include/base/system/ioport.h -- and the legacy devices a PC still has, the PS/2 controller
// among them, are reachable no other way.
ACPI_STATUS readResource(ACPI_RESOURCE *resource, void *context) {
  auto &device = *static_cast<Device *>(context);

  auto address = [&](uint64_t start, uint64_t length) {
    if (length) {
      device.registers.push_back({.address = start, .size = length});
    }
  };

  // Ports above the sixteen bits an x86 I/O address has are not something a descriptor can mean, so
  // a range that does not fit is dropped rather than truncated into one that names other hardware.
  auto ports = [&](uint64_t start, uint64_t length) {
    if (length && (start + length <= 0x10000)) {
      device.ports.push_back(
          {.base = static_cast<uint32_t>(start), .count = static_cast<uint32_t>(length)});
    }
  };

  // Triggering and polarity are spelled the way ACPI spells them rather than the way they read:
  // ACPI_LEVEL_SENSITIVE is zero and ACPI_EDGE_SENSITIVE is one, which is the opposite way round
  // from every other encoding of the same idea in this tree.
  //
  // Only the first interrupt of the first descriptor is kept. A device that names several is naming
  // the lines it could be configured onto, and there is one handle to hand over.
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

    // An IRQ descriptor names an ISA interrupt and an extended one names a global system interrupt.
    // They are the same number only for a line the MADT published no override for; where it did,
    // the firmware moved the line and said so there, and publishing the number the device used to
    // have would hand a driver a line nothing raises.
    if (isaNumbering) {
      interruptOverride(number, number, flags);
    }

    device.interrupt = {.number = number, .flags = flags, .present = true};
  };

  switch (resource->Type) {
  // Both spellings of a fixed port range. The first is what a device with a decode width declares
  // and the second is the ten-bit ISA form; QEMU's namespace uses the first for every one of them.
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

  // The three address descriptors are one shape at three widths, and each of them describes memory,
  // I/O or bus numbers depending on a field. A bus-number range is the third and is dropped: it
  // says which buses a bridge forwards, which is not a resource anything is handed.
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

// One device out of the namespace.
//
// _HID first and then every _CID, which is the order the specification puts them in and so the
// order a match should walk: a device's hardware identifier says what it is, and its compatible
// identifiers say what else it can be driven as.
//
// A device with neither is not written down. AcpiGetDevices reports every object of device type
// whether or not it has an identifier, and one that has none is something the firmware used to
// organise its own namespace.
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

  // The full path, which is what a person reading the log recognises a device by. Truncated rather
  // than dropped if it does not fit: a namespace this deep is not something to lose the device
  // over.
  char path[128] = {};
  ACPI_BUFFER buffer = {sizeof(path), path};
  if (ACPI_SUCCESS(AcpiGetName(object, ACPI_FULL_PATHNAME, &buffer))) {
    device.name = path;
  }

  // A device with no _CRS is not an error. Plenty describe themselves entirely through methods and
  // have nothing memory mapped at all, and the identifiers are still worth publishing.
  char crs[] = METHOD_NAME__CRS;
  AcpiWalkResources(object, crs, readResource, &device);

  // A PCI host bridge's first register window is its configuration space, which is what the virt
  // board's devicetree already makes the first entry of its own bridge's reg. It is not in _CRS --
  // that describes what the bridge forwards rather than how it is programmed -- so it comes from
  // the MCFG table and goes in front of what _CRS gave.
  //
  // One rule on both machines: a driver that claims a host bridge maps registers[0] and is looking
  // at configuration space.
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
      base::logError("%s has no MCFG entry, so nothing can enumerate it.", device.name.c_str());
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
