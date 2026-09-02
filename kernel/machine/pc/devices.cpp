/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ACPI device enumeration
 *   Desktop Kernel Core Component
 **********************************************************/
#include "boot_int.h"
#include <kernel/acpi.h>
#include <kernel/debug.h>
#include <kernel/device_table.h>

namespace desktop::kernel::boot {
namespace {

// One resource out of a device's _CRS.
//
// Memory windows and interrupts are what the device table carries, and everything else is dropped:
// a range of I/O ports has nowhere to go, because a user process cannot reach one -- IOPL is zero
// for every thread and the task state segment carries no permission bitmap -- and a resource
// nothing can be handed is a resource better left out than written down as if it could be.
ACPI_STATUS readResource(ACPI_RESOURCE *resource, void *context) {
  auto &device = *static_cast<DeviceTableEntry *>(context);

  auto address = [&](uint64_t start, uint64_t length) {
    if (length) {
      device.reg(start, length);
    }
  };

  // Triggering and polarity are spelled the way ACPI spells them rather than the way they read:
  // ACPI_LEVEL_SENSITIVE is zero and ACPI_EDGE_SENSITIVE is one, which is the opposite way round
  // from every other encoding of the same idea in this tree.
  auto interrupt = [&](uint32_t number, UINT8 triggering, UINT8 polarity) {
    uint32_t flags = 0;
    if (triggering == ACPI_LEVEL_SENSITIVE) {
      flags |= kInterruptLevel;
    }

    if (polarity == ACPI_ACTIVE_LOW) {
      flags |= kInterruptActiveLow;
    }

    device.interrupt(number, flags);
  };

  switch (resource->Type) {
  case ACPI_RESOURCE_TYPE_FIXED_MEMORY32:
    address(resource->Data.FixedMemory32.Address, resource->Data.FixedMemory32.AddressLength);
    break;

  case ACPI_RESOURCE_TYPE_MEMORY32:
    address(resource->Data.Memory32.Minimum, resource->Data.Memory32.AddressLength);
    break;

  // The three address descriptors are one shape at three widths, and each of them describes memory,
  // I/O or bus numbers depending on a field. Only the first is a register window.
  case ACPI_RESOURCE_TYPE_ADDRESS16:
    if (resource->Data.Address16.ResourceType == ACPI_MEMORY_RANGE) {
      address(resource->Data.Address16.Address.Minimum,
              resource->Data.Address16.Address.AddressLength);
    }

    break;

  case ACPI_RESOURCE_TYPE_ADDRESS32:
    if (resource->Data.Address32.ResourceType == ACPI_MEMORY_RANGE) {
      address(resource->Data.Address32.Address.Minimum,
              resource->Data.Address32.Address.AddressLength);
    }

    break;

  case ACPI_RESOURCE_TYPE_ADDRESS64:
    if (resource->Data.Address64.ResourceType == ACPI_MEMORY_RANGE) {
      address(resource->Data.Address64.Address.Minimum,
              resource->Data.Address64.Address.AddressLength);
    }

    break;

  // The number here is an ISA interrupt, which is what installInterruptHandler takes and what the
  // MADT's overrides are applied to when the IO APIC entry is programmed. Reconciling those with
  // the global system interrupts an extended descriptor names is the work that comes with growing
  // the controller past the legacy sixteen lines.
  case ACPI_RESOURCE_TYPE_IRQ:
    for (UINT8 i = 0; i < resource->Data.Irq.InterruptCount; ++i) {
      interrupt(resource->Data.Irq.Interrupts[i], resource->Data.Irq.Triggering,
                resource->Data.Irq.Polarity);
    }

    break;

  case ACPI_RESOURCE_TYPE_EXTENDED_IRQ:
    for (UINT8 i = 0; i < resource->Data.ExtendedIrq.InterruptCount; ++i) {
      interrupt(resource->Data.ExtendedIrq.Interrupts[i], resource->Data.ExtendedIrq.Triggering,
                resource->Data.ExtendedIrq.Polarity);
    }

    break;

  default:
    break;
  }

  return AE_OK;
}

// Where configuration space is memory mapped, out of the MCFG table.
//
// A PCI bus is enumerated by reading configuration space, and the only way to reach it from ring
// three is a window in memory: the other way is a pair of I/O ports, and a program cannot touch
// one. So a host bridge with no MCFG entry is a bus nothing outside the kernel can enumerate, and
// saying so at boot is better than a bus driver that maps nothing and reports no devices.
//
// The window is the whole of what the segment describes: two hundred and fifty-six buses of two
// hundred and fifty-six functions of four kilobytes each, less whatever bus range the entry names.
bool configurationWindow(uint16_t segment, DeviceRegister &window) {
  char signature[] = ACPI_SIG_MCFG;
  ACPI_TABLE_HEADER *header = nullptr;
  if (AcpiGetTable(signature, 1, &header) != AE_OK) {
    return false;
  }

  auto entry = reinterpret_cast<const ACPI_MCFG_ALLOCATION *>(
      reinterpret_cast<const uint8_t *>(header) + sizeof(ACPI_TABLE_MCFG));
  auto end = reinterpret_cast<const uint8_t *>(header) + header->Length;

  for (; reinterpret_cast<const uint8_t *>(entry + 1) <= end; ++entry) {
    if (entry->PciSegment != segment) {
      continue;
    }

    auto buses = uint64_t{entry->EndBusNumber} - entry->StartBusNumber + 1;
    window.address = entry->Address + (uint64_t{entry->StartBusNumber} << 20);
    window.size = buses << 20;
    window.busAddress = window.address;
    return true;
  }

  return false;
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
  auto &builder = *static_cast<DeviceTableBuilder *>(context);

  ACPI_DEVICE_INFO *info = nullptr;
  if (AcpiGetObjectInfo(object, &info) != AE_OK) {
    return AE_OK;
  }

  DeviceTableEntry device;

  if (info->Valid & ACPI_VALID_HID) {
    device.identifier(std::string("acpi:") + info->HardwareId.String);
  }

  if (info->Valid & ACPI_VALID_CID) {
    for (UINT32 i = 0; i < info->CompatibleIdList.Count; ++i) {
      device.identifier(std::string("acpi:") + info->CompatibleIdList.Ids[i].String);
    }
  }

  ACPI_FREE(info);

  if (!device.describesDevice()) {
    return AE_OK;
  }

  // The full path, which is what a person reading the table recognises a device by. Truncated
  // rather than dropped if it does not fit: a namespace this deep is not something to lose the
  // device over.
  char path[128] = {};
  ACPI_BUFFER buffer = {sizeof(path), path};
  if (AcpiGetName(object, ACPI_FULL_PATHNAME, &buffer) == AE_OK) {
    device.name = path;
  }

  // A device with no _CRS is not an error. Plenty describe themselves entirely through methods and
  // have nothing memory mapped at all, and the identifiers are still worth writing down.
  char crs[] = METHOD_NAME__CRS;
  AcpiWalkResources(object, crs, readResource, &device);

  // A PCI host bridge's first register window is its configuration space, which is what the virt
  // board's devicetree already makes the first entry of its own bridge's reg. It is not in _CRS --
  // that describes what the bridge forwards rather than how it is programmed -- so it comes from
  // the MCFG table and goes in front of what _CRS gave.
  //
  // One rule on both machines: a driver that claims a host bridge maps registers[0] and is looking
  // at configuration space.
  if (device.identifiers.front() == "acpi:PNP0A03" ||
      device.identifiers.front() == "acpi:PNP0A08") {
    DeviceRegister window = {};
    if (configurationWindow(0, window)) {
      device.registers.insert(device.registers.begin(), window);
    } else {
      DbgPrintf("%s has no MCFG entry, so nothing outside the kernel can enumerate it",
                device.name.c_str());
    }
  }

  builder.add(device);
  return AE_OK;
}
} // namespace

size_t acpiDevices(DeviceTableBuilder &builder) {
  auto before = builder.count();
  auto status = AcpiGetDevices(nullptr, readDevice, &builder, nullptr);
  if (status != AE_OK) {
    DbgPrintf("Walking the ACPI namespace failed: %x", status);
  }

  return builder.count() - before;
}
} // namespace desktop::kernel::boot
