/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   NVMe controllers on PCI Express
 *   Desktop Drivers
 **********************************************************/
#include "controller.h"

#include <base/vmar.h>
#include <pci/pci.h>
#include <vector>

// NVMe controllers on PCI Express, which are functions of class 01:08:02. See
// drivers/README.md#nvme.
namespace desktop::nvme {
namespace {
constexpr size_t kPageSize = 0x1000;

class PciAttachment : public Attachment {
public:
  // The controller's registers are in the first base address register (NVM Express Base
  // Specification 2.0, 3.1.4). The function's message interrupts may need another.
  base::Async<bool> attach(Bound bound, rpc::DeviceManager::Client &manager,
                           const char *&reason) override {
    access_ = &bound.access;
    pci_.probe(map(std::move(bound.registers), bound.description.getRegisterOffset(),
                   bound.description.getRegisterSize()));

    constexpr unsigned kRegisterIndex = 0;
    auto needed = pci_.neededRegisters() | (1u << kRegisterIndex);
    for (unsigned bar = 0; bar < 6; ++bar) {
      if (!(needed & (1u << bar))) {
        continue;
      }

      auto request = manager.regionRequest();
      request.setIndex(1 + bar);
      auto response = co_await request.send();
      if (!response.ok()) {
        reason = "a required base address register was not assigned";
        co_return false;
      }
      bars_[bar] = map(base::Pageset(response.handles.pages.release()),
                       response.results().getOffset(), response.results().getSize());
    }

    registers_ = bars_[kRegisterIndex];
    if (!registers_) {
      reason = "the base address register holding the controller's registers is absent";
      co_return false;
    }
    co_return true;
  }

  size_t interrupts() const override { return pci_.vectorCount(); }

  std::optional<base::Interrupt> addInterrupt(uint32_t processor) override {
    pci::Message message{};
    try {
      auto interrupt = base::Interrupt(
          base::InterruptRef::createMessage(*access_, message.address, message.data, processor));
      messages_.push_back(message);
      return interrupt;
    } catch (const std::exception &) {
      return std::nullopt;
    }
  }

  bool programInterrupts(const char *&reason) override {
    return pci_.programVectors(bars_, messages_.data(), static_cast<unsigned>(messages_.size()),
                               reason);
  }

private:
  volatile uint8_t *map(base::Pageset pages, uint64_t offset, uint64_t size) {
    auto extent = (static_cast<size_t>(offset + size) + kPageSize - 1) & ~(kPageSize - 1);
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, extent);
    auto mapped = mapping.map(pages, extent, MemoryPermissions::kReadWrite,
                              MemoryCache::kStrongUncacheable, 0, mapping.start());
    pages_.push_back(std::move(pages));
    mappings_.push_back(std::move(mapping));
    return reinterpret_cast<volatile uint8_t *>(mapped) + offset;
  }

  const base::Device *access_ = nullptr;
  pci::Function pci_;
  std::vector<base::Pageset> pages_;
  std::vector<base::Vmar> mappings_;
  volatile uint8_t *bars_[6] = {};
  std::vector<pci::Message> messages_;
};
} // namespace
} // namespace desktop::nvme

int main(int, char *[], char *[]) {
  using namespace desktop;
  return nvme::run([](base::Executor &) { return std::make_unique<nvme::PciAttachment>(); });
}
