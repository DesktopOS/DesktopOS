/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Controllers on PCIe
 *   Desktop Drivers
 **********************************************************/
#include "pcie.h"

#include <base/log.h>
#include <exception>
#include <iterator>
#include <utility>

namespace desktop::bluetooth {
namespace {
constexpr size_t kPageSize = 0x1000;

size_t roundUp(size_t size) { return (size + kPageSize - 1) & ~(kPageSize - 1); }
} // namespace

base::Async<bool> PcieFunction::claim(const std::string &name, base::Pageset configuration,
                                      size_t offset, size_t size, base::Device access,
                                      rpc::DeviceManager::Client &manager, unsigned windows,
                                      bool table) {
  configurationPages_ = std::move(configuration);
  access_ = std::move(access);
  if (!access_.valid() || (size < kPageSize)) {
    co_return false;
  }

  try {
    auto rounded = roundUp(offset + size);
    configurationMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    configuration_ = reinterpret_cast<volatile uint8_t *>(configurationMapping_.map(
                         configurationPages_, rounded, MemoryPermissions::kReadWrite,
                         MemoryCache::kStrongUncacheable, 0, configurationMapping_.start())) +
                     offset;
    pci_.probe(configuration_, table);
  } catch (const std::exception &thrown) {
    base::logError("Could not map %s: %s.", name.c_str(), thrown.what());
    co_return false;
  }

  auto needed = pci_.neededRegisters() | windows;
  for (unsigned bar = 0; bar < std::size(bars_); ++bar) {
    if (!(needed & (1u << bar))) {
      continue;
    }
    auto request = manager.regionRequest();
    request.setIndex(1 + bar);
    auto response = co_await request.send();
    if (!response.ok()) {
      base::logWarning("Declining %s: register window %u is missing.", name.c_str(), bar);
      co_return false;
    }
    try {
      auto at = static_cast<size_t>(response.results().getOffset());
      auto length = static_cast<size_t>(response.results().getSize());
      auto rounded = roundUp(at + length);
      regions_.emplace_back(response.handles.pages.release());
      regionMappings_.push_back(base::Vmar::reserve(kCurrentAddressSpace, rounded));
      auto mapped = regionMappings_.back().map(
          regions_.back(), rounded, MemoryPermissions::kReadWrite, MemoryCache::kStrongUncacheable,
          0, regionMappings_.back().start());
      bars_[bar] = reinterpret_cast<volatile uint8_t *>(mapped) + at;
      sizes_[bar] = length;
    } catch (const std::exception &thrown) {
      base::logError("Could not map %s's register window %u: %s.", name.c_str(), bar,
                     thrown.what());
      co_return false;
    }
  }

  try {
    interrupt_ = base::InterruptRef::createMessage(access_, messageAddress_, messageData_);
  } catch (const std::exception &thrown) {
    base::logWarning("Declining %s: it has no message interrupt (%s).", name.c_str(),
                     thrown.what());
    co_return false;
  }
  co_return programInterrupt(name);
}

bool PcieFunction::programInterrupt(const std::string &name) {
  const char *reason = nullptr;
  if (!pci_.programOneVector(bars_, messageAddress_, messageData_, reason)) {
    base::logWarning("%s has no message interrupt: %s.", name.c_str(), reason);
    return false;
  }
  return true;
}
} // namespace desktop::bluetooth
