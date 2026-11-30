/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Firmware variables the loader passed on
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"

#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/vmar.h>
#include <cstring>
#include <desktop/firmware_variables.h>
#include <exception>

namespace desktop::acpi {
namespace {
constexpr uint64_t kPageSize = 0x1000;

std::vector<FirmwareVariable> Variables;
} // namespace

bool readFirmwareVariables(uint64_t address, uint64_t size) {
  if (size < sizeof(FirmwareVariablesHeader)) {
    return false;
  }

  // Copied once, at bind, before any caller can ask, so the list needs no lock.
  std::vector<uint8_t> bytes(size);
  try {
    auto base = address & ~uint64_t{kPageSize - 1};
    auto extent = (address + size + kPageSize - 1 - base) & ~uint64_t{kPageSize - 1};
    auto pages = base::PagesetRef::createPhysical(base::systemHandle(), base, extent);
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, extent);
    auto *at = reinterpret_cast<const uint8_t *>(mapping.map(
        pages, extent, MemoryPermissions::kRead, MemoryCache::kWriteBack, 0, mapping.start()));
    memcpy(bytes.data(), at + (address - base), size);
  } catch (const std::exception &thrown) {
    base::logError("The firmware variables could not be read: %s.", thrown.what());
    return false;
  }

  FirmwareVariablesHeader header;
  memcpy(&header, bytes.data(), sizeof(header));
  if (header.magic != kFirmwareVariablesMagic || header.size > size) {
    base::logError("The firmware variables the loader passed on are malformed.");
    return false;
  }

  uint64_t at = sizeof(header);
  for (uint32_t index = 0; index < header.count; ++index) {
    FirmwareVariableEntry entry;
    if (at + sizeof(entry) > header.size) {
      break;
    }
    memcpy(&entry, bytes.data() + at, sizeof(entry));
    auto stride = firmwareVariableStride(entry);
    if (at + stride > header.size) {
      break;
    }

    FirmwareVariable variable;
    memcpy(variable.vendor, entry.vendor, sizeof(variable.vendor));
    variable.attributes = entry.attributes;
    auto *name = reinterpret_cast<const char *>(bytes.data() + at + sizeof(entry));
    variable.name.assign(name, entry.nameSize);
    auto *value = bytes.data() + at + sizeof(entry) + entry.nameSize;
    variable.value.assign(value, value + entry.valueSize);
    Variables.push_back(std::move(variable));
    at += stride;
  }

  if (Variables.size() != header.count) {
    base::logError("The firmware variables the loader passed on end early, after %zu of %u.",
                   Variables.size(), header.count);
  }
  return true;
}

const FirmwareVariable *findFirmwareVariable(std::string_view name, const uint8_t (&vendor)[16]) {
  for (const auto &variable : Variables) {
    if (variable.name == name && !memcmp(variable.vendor, vendor, sizeof(vendor))) {
      return &variable;
    }
  }
  return nullptr;
}

size_t firmwareVariableCount() { return Variables.size(); }
} // namespace desktop::acpi
