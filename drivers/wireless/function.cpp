/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A PCI function an OpenBSD driver drives
 *   Desktop Drivers
 **********************************************************/
#include "function.h"

#include "bsd/host.h"

#include <base/error.h>
#include <base/log.h>
#include <base/rpc/client.h>
#include <iterator>
#include <thread>
#include <utility>

namespace desktop::wireless {
namespace {
constexpr size_t kPageSize = 0x1000;
constexpr size_t kConfigurationSize = 0x1000;
} // namespace

void Interrupts::start(const std::string &name) {
  // Edge-triggered: a level binding would be offered again as each packet was taken, before the
  // thread acknowledges, and run the handler a second time for nothing. The acknowledgment discards
  // anything that arrived before the binding, which would otherwise leave the signal set and
  // nothing after it reported. No handler is established until the function is attached.
  interrupt_.waitAsync(port_.handle(), kInterruptKey, kSignalReady, kWaitEdge);
  interrupt_.acknowledge();
  std::thread([this, name] { run(name); }).detach();
}

void Interrupts::run(const std::string &name) {
  for (;;) {
    auto packet = port_.wait();
    if (packet.status != static_cast<int32_t>(SystemCallError::kSuccess)) {
      base::logError("Waiting for %s's interrupt failed (%d).", name.c_str(), packet.status);
      return;
    }
    interrupt_.acknowledge();
    bsd_host_lock();
    bsd_pci_interrupt(&pci_);
    if (after_) {
      after_();
    }
    bsd_host_unlock();
  }
}

base::Async<bool> Function::claim(base::Executor &executor, const std::string &name,
                                  const ::Device::Reader &description, base::Pageset registers,
                                  base::Device device, base::Channel manager, unsigned windows,
                                  Messages messages) {
  configurationPages_ = std::move(registers);
  access = std::move(device);
  if (!access.valid() || (description.getRegisterSize() < kConfigurationSize)) {
    co_return false;
  }

  try {
    auto extent =
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
    auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);
    configurationMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    configuration = reinterpret_cast<volatile uint8_t *>(configurationMapping_.map(
                        configurationPages_, rounded, MemoryPermissions::kReadWrite,
                        MemoryCache::kStrongUncacheable, 0, configurationMapping_.start())) +
                    description.getRegisterOffset();
    pci.probe(configuration, messages == Messages::kAny);
  } catch (const std::exception &thrown) {
    base::logError("Could not map %s: %s.", name.c_str(), thrown.what());
    co_return false;
  }

  base::rpc::Client transport(executor, std::move(manager), rpc::DeviceManager::kInterfaceId);
  rpc::DeviceManager::Client client(transport);
  transport.start();

  auto needed = pci.neededRegisters() | windows;
  for (unsigned bar = 0; bar < std::size(bars_); ++bar) {
    if (!(needed & (1u << bar))) {
      continue;
    }

    auto request = client.regionRequest();
    request.setIndex(1 + bar);
    auto response = co_await request.send();
    if (!response.ok()) {
      base::logWarning("Declining %s: register window %u is missing.", name.c_str(), bar);
      co_return false;
    }

    try {
      auto offset = static_cast<size_t>(response.results().getOffset());
      auto size = static_cast<size_t>(response.results().getSize());
      auto rounded = (offset + size + kPageSize - 1) & ~(kPageSize - 1);
      regions_.emplace_back(response.handles.pages.release());
      regionMappings_.push_back(base::Vmar::reserve(kCurrentAddressSpace, rounded));
      auto mapped = regionMappings_.back().map(
          regions_.back(), rounded, MemoryPermissions::kReadWrite, MemoryCache::kStrongUncacheable,
          0, regionMappings_.back().start());
      bars_[bar] = reinterpret_cast<volatile uint8_t *>(mapped) + offset;
      layer.windows[bar] = bars_[bar];
      layer.window_sizes[bar] = size;
    } catch (const std::exception &thrown) {
      base::logError("Could not map %s's register window %u: %s.", name.c_str(), bar,
                     thrown.what());
      co_return false;
    }
  }
  transport.stop();

  try {
    interrupt_ = base::InterruptRef::createMessage(access, messageAddress_, messageData_);
  } catch (const std::exception &thrown) {
    base::logWarning("Declining %s: it has no message interrupt (%s).", name.c_str(),
                     thrown.what());
    co_return false;
  }
  const char *reason = nullptr;
  if (!pci.programOneVector(bars_, messageAddress_, messageData_, reason)) {
    base::logWarning("Declining %s: %s.", name.c_str(), reason ? reason : "no message interrupt");
    co_return false;
  }
  layer.configuration = configuration;
  layer.interrupt = pci.usesMsix() ? BSD_PCI_MSIX : BSD_PCI_MSI;
  co_return true;
}

void Function::start(const std::string &name) {
  interrupts = std::make_unique<Interrupts>(std::move(interrupt_), layer);
  interrupts->start(name);
}

bool Function::restoreInterrupt() {
  const char *reason = nullptr;
  return pci.programOneVector(bars_, messageAddress_, messageData_, reason);
}
} // namespace desktop::wireless
