/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   IOMMU test device
 *   Desktop IOMMU Test Driver
 **********************************************************/
#include <base/async.h>
#include <base/channel.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/system/object.h>
#include <base/vmar.h>
#include <chrono>
#include <cstring>
#include <device.rpc.h>
#include <devicetree.rpc.h>
#include <iommutest.rpc.h>
#include <memory>
#include <optional>
#include <pci.rpc.h>
#include <pci/pci.h>
#include <service_registry.rpc.h>
#include <string>
#include <thread>
#include <vector>

// Drives QEMU's iommu-testdev, a PCI function that writes a pattern to the device address its
// registers name, through whatever IOMMU is in front of it, and reports whether the write was
// refused. Installed only in the test media. The suite asks it, on the name iommutest, to check
// that a write to memory allocated for the device lands there, and, when an IOMMU translates the
// device, that writes anywhere else are refused and counted as the device's faults. See
// kernel/iommu.md.
//
// The device then reads the pattern back from a physical address, which a driver does not know, so
// it is given zero and its own comparison ignored: whether a write landed is read from the memory,
// and whether it was refused from the device's result.
//
// The Mac model's own device (tools/macmodel/pcie.cpp) has the same registers, and sends a message
// interrupt after each transfer. It is described in the devicetree, as a Mac's wireless card is.
//
// The suite also ends the driver with the device holding work (abandon, then end), to check the
// Device Manager keeps the ended driver's memory the device's until a later driver says it reset
// the device. Every transfer here ends with the device disarmed, which reads idle again, so a
// device a driver of this kind left reads idle, or busy if it was left a write pending.
namespace desktop::iommutest {
namespace {
constexpr size_t kPageSize = 0x1000;

// BAR0's registers.
constexpr size_t kTrigger = 0x00;
constexpr size_t kAddressLow = 0x04;
constexpr size_t kAddressHigh = 0x08;
constexpr size_t kLength = 0x0c;
constexpr size_t kResult = 0x10;
constexpr size_t kDoorbell = 0x14;
constexpr size_t kPhysicalLow = 0x1c;
constexpr size_t kPhysicalHigh = 0x20;
constexpr size_t kRegistersSize = 0x1000;

constexpr uint32_t kArm = 1;
constexpr uint32_t kDisarm = 0;
constexpr uint32_t kIdle = 0xffffffffu;
constexpr uint32_t kBusy = 0xfffffffeu;
constexpr uint32_t kRefused = 0xdead0002u;
constexpr uint32_t kPattern = 0x12345678u;

// The last page below 39 bits, which every unit's tables translate, above all memory on every
// machine this runs on, so no allocation is ever there.
constexpr uint64_t kStrayAddress = 0x7ffffff000;

// How long a fault takes to be counted: the unit's interrupt, then a DPC. And a message interrupt.
constexpr auto kFaultWait = std::chrono::seconds(1);

constexpr const char *kCompatible = "pci1b36,5";

class Tester final : public rpc::IommuTest::Service {
public:
  Tester() = default;

  void attach(base::Device access, volatile uint8_t *registers) {
    access_ = std::move(access);
    registers_ = registers;
  }

  // A device's message interrupt, and what one that has message interrupts is to have as well:
  // whether the devicetree has the device, and whether the bus could reset it.
  void attachInterrupt(base::Interrupt interrupt, bool described, bool resets) {
    interrupt_ = std::move(interrupt);
    described_ = described;
    resets_ = resets;
  }

  // Whether an ended driver left the device armed with a write pending, as abandon does.
  static bool pending(volatile uint8_t *registers) {
    return *reinterpret_cast<volatile uint32_t *>(registers + kResult) == kBusy;
  }

  // Whether the registers read as an iommu-testdev's that this driver, or none, left: idle, or
  // busy with a write pending. QEMU's pci-testdev has the same identifiers and reads neither.
  static bool recognized(volatile uint8_t *registers) {
    auto result = *reinterpret_cast<volatile uint32_t *>(registers + kResult);
    return (result == kIdle) || (result == kBusy);
  }

  // Cancels whatever an earlier driver left the device doing: it disarms, which drops a pending
  // write, and forgets the address.
  static void reset(volatile uint8_t *registers) {
    auto write = [registers](size_t offset, uint32_t value) {
      *reinterpret_cast<volatile uint32_t *>(registers + offset) = value;
    };
    write(kDoorbell, kDisarm);
    write(kAddressLow, 0);
    write(kAddressHigh, 0);
    write(kLength, 0);
  }

  base::rpc::Handled abandon(AbandonContext context) override {
    if (!registers_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // Once the process ends, only the device's record of this keeps the page.
    uint64_t address = 0;
    abandoned_ = access_.allocate(kPageSize, 0, &address);
    program(address);
    if (context.params().getPending()) {
      write(kDoorbell, kArm);
    }

    base::logInfo("Gave the device device address %llx%s, for the driver after this one.",
                  static_cast<unsigned long long>(address),
                  context.params().getPending() ? " and a write to it pending" : "");
    context.results().setAddress(address);
    context.reply();
    co_return;
  }

  base::rpc::Handled end(EndContext) override {
    base::processExit(0);
    co_return;
  }

  base::rpc::Handled write(WriteContext context) override {
    if (!registers_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto before = faults();
    context.results().setRefused(transfer(context.params().getAddress()) == kRefused);
    context.results().setFaulted(faultCounted(before));
    context.reply();
    co_return;
  }

  base::rpc::Handled check(CheckContext context) override {
    std::vector<std::string> failures;
    auto translated = false;

    if (!registers_) {
      failures.emplace_back("no iommu-testdev was bound");
    } else {
      translated = (access_.info().device.flags & kDeviceTranslated) != 0;
      run(translated, failures);
    }

    auto results = context.results();
    results.setTranslated(translated);
    auto list = results.initFailures(static_cast<unsigned>(failures.size()));
    for (unsigned i = 0; i < failures.size(); ++i) {
      list.set(i, failures[i].c_str());
    }

    context.reply();
    co_return;
  }

private:
  void write(size_t offset, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(registers_ + offset) = value;
  }

  uint32_t read(size_t offset) {
    return *reinterpret_cast<volatile uint32_t *>(registers_ + offset);
  }

  // Gives the device a write of the pattern at `address`, not yet armed.
  void program(uint64_t address) {
    write(kAddressLow, static_cast<uint32_t>(address));
    write(kAddressHigh, static_cast<uint32_t>(address >> 32));
    write(kPhysicalLow, 0);
    write(kPhysicalHigh, 0);
    write(kLength, sizeof(kPattern));
  }

  // Has the device write the pattern at `address`, and returns its result: kRefused if the write
  // did not complete. Leaves the device idle.
  uint32_t transfer(uint64_t address) {
    program(address);
    write(kDoorbell, kArm);

    // Reading the trigger register runs the transfer before the read returns.
    (void)read(kTrigger);
    auto result = read(kResult);
    write(kDoorbell, kDisarm);
    return result;
  }

  uint64_t faults() { return access_.info().device.faults; }

  // Whether the device's fault count passes `before` within kFaultWait.
  bool faultCounted(uint64_t before) {
    auto until = std::chrono::steady_clock::now() + kFaultWait;
    while (std::chrono::steady_clock::now() < until) {
      if (faults() > before) {
        return true;
      }

      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    return false;
  }

  // Whether the device's message interrupt arrives after each of two transfers to `address`. The
  // second shows that taking the first left the line able to be raised.
  bool interrupts(uint64_t address) {
    for (auto i = 0; i < 2; ++i) {
      (void)interrupt_.acknowledge();
      (void)transfer(address);
      auto until = std::chrono::steady_clock::now() + kFaultWait;
      while (!interrupt_.acknowledge()) {
        if (std::chrono::steady_clock::now() > until) {
          return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    }
    return true;
  }

  struct Mapped {
    base::Pageset pages;
    base::Vmar mapping;
    volatile uint32_t *words = nullptr;
  };

  Mapped map(base::Pageset pages, size_t size) {
    Mapped mapped;
    mapped.pages = std::move(pages);
    mapped.mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
    mapped.words = reinterpret_cast<volatile uint32_t *>(
        mapped.mapping.map(mapped.pages, size, MemoryPermissions::kReadWrite,
                           MemoryCache::kWriteBack, 0, mapped.mapping.start()));
    return mapped;
  }

  void run(bool translated, std::vector<std::string> &failures) {
    // Memory allocated for the device: the write lands where the driver reads it.
    uint64_t own = 0;
    auto mine = map(access_.allocate(kPageSize, 0, &own), kPageSize);
    mine.words[0] = 0;
    if ((transfer(own) == kRefused) || (mine.words[0] != kPattern)) {
      failures.emplace_back("a write to the device's own memory did not land");
    }
    if (interrupt_.valid() && !interrupts(own)) {
      failures.emplace_back("the device's message interrupt did not arrive");
    }
    if (interrupt_.valid() && !described_) {
      failures.emplace_back("the devicetree's node for the device was not found");
    }
    if (interrupt_.valid() && !resets_) {
      failures.emplace_back("the bus did not reset the device and bring its windows back");
    }

    // A run of addresses: aligned as a block of its size, and its last page is its own.
    constexpr size_t kRun = 16 * kPageSize;
    uint64_t run = 0;
    auto block = map(access_.allocateContiguous(kRun, 0, run), kRun);
    if (run % kRun) {
      failures.emplace_back("a contiguous run is not aligned to its size");
    }

    block.words[(kRun - kPageSize) / sizeof(uint32_t)] = 0;
    if ((transfer(run + kRun - kPageSize) == kRefused) ||
        (block.words[(kRun - kPageSize) / sizeof(uint32_t)] != kPattern)) {
      failures.emplace_back("a write to the last page of a contiguous run did not land");
    }

    if (!translated) {
      return;
    }

    // An address nothing was allocated at.
    auto before = faults();
    if (transfer(kStrayAddress) != kRefused) {
      failures.emplace_back("a write where nothing was allocated was not refused");
    }

    if (!faultCounted(before)) {
      failures.emplace_back("a refused write was not counted as the device's fault");
    }

    // Memory the device had, once unmapped: its entries are gone before the call returns.
    uint64_t gone = 0;
    auto unmapped = access_.allocate(kPageSize, 0, &gone);
    access_.unmap(unmapped);
    if (transfer(gone) != kRefused) {
      failures.emplace_back("a write to unmapped memory was not refused");
    }

    // Enough for a large page: one run from a multiple of its size, which the unit may map with one
    // where the memory behind it is one too.
    constexpr size_t kLarge = 2 << 20;
    std::vector<uint64_t> addresses(kLarge / kPageSize);
    auto large = map(access_.allocate(kLarge, 0, addresses.data()), kLarge);
    if ((addresses.front() % kLarge) ||
        (addresses.back() != addresses.front() + kLarge - kPageSize)) {
      failures.emplace_back("2 MB of memory is not one aligned run");
    }

    large.words[(kLarge - kPageSize) / sizeof(uint32_t)] = 0;
    if ((transfer(addresses.back()) == kRefused) ||
        (large.words[(kLarge - kPageSize) / sizeof(uint32_t)] != kPattern)) {
      failures.emplace_back("a write to the last page of 2 MB did not land");
    }

    access_.unmap(large.pages);
    if (transfer(addresses.back()) != kRefused) {
      failures.emplace_back("a write to 2 MB of unmapped memory was not refused");
    }
  }

  base::Device access_;
  volatile uint8_t *registers_ = nullptr;
  base::Interrupt interrupt_;
  bool described_ = false;
  bool resets_ = false;
  base::Pageset abandoned_;
};

class Driver final : public rpc::DriverProvider::Service {
public:
  Driver(base::Executor &executor, Tester &tester) : executor_(executor), tester_(tester) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Channel bus = context.paramHandles.transport.take();
    base::Channel told = context.paramHandles.manager.take();
    base::Pageset configurationPages(context.paramHandles.registers.release());
    base::Pageset dma = context.paramHandles.dma.take();
    base::Device access = context.paramHandles.access.take();

    if (bound_ || !configurationPages.valid() || !access.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    try {
      auto extent =
          static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
      auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);
      configurationMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
      auto configuration = reinterpret_cast<volatile uint8_t *>(configurationMapping_.map(
                               configurationPages, rounded, MemoryPermissions::kReadWrite,
                               MemoryCache::kStrongUncacheable, 0, configurationMapping_.start())) +
                           description.getRegisterOffset();

      // Memory decoding, for the registers, and bus mastering, for the writes.
      pci_.probe(configuration);
      configurationPages_ = std::move(configurationPages);
    } catch (const std::exception &thrown) {
      base::logError("Could not map %s: %s.", name.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    base::rpc::Client transport(executor_, std::move(told), rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(transport);
    transport.start();

    auto request = manager.regionRequest();
    request.setIndex(1);
    auto response = co_await request.send();
    transport.stop();
    if (!response.ok() || (response.results().getSize() < kRegistersSize)) {
      base::logWarning("Declining %s: its register window is missing.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    volatile uint8_t *registers = nullptr;
    try {
      auto offset = static_cast<size_t>(response.results().getOffset());
      auto rounded = (offset + kRegistersSize + kPageSize - 1) & ~(kPageSize - 1);
      registerPages_ = base::Pageset(response.handles.pages.release());
      registerMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
      registers = reinterpret_cast<volatile uint8_t *>(registerMapping_.map(
                      registerPages_, rounded, MemoryPermissions::kReadWrite,
                      MemoryCache::kStrongUncacheable, 0, registerMapping_.start())) +
                  offset;
    } catch (const std::exception &thrown) {
      base::logError("Could not map %s's registers: %s.", name.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (!Tester::recognized(registers)) {
      base::logInfo("Declining %s: it is not an iommu-testdev.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // A device an ended driver left with a write pending is taken as it is, as a driver that cannot
    // reset its device would, so the suite can check the ended driver's memory is still the
    // device's. Any other is reset.
    auto reset = !Tester::pending(registers);
    if (reset) {
      Tester::reset(registers);
    }

    if (pci_.vectorCount()) {
      const char *reason = nullptr;
      try {
        uint64_t address = 0;
        uint32_t data = 0;
        auto interrupt = base::InterruptRef::createMessage(access, address, data);
        if (!pci_.programOneVector(nullptr, address, data, reason)) {
          base::logError("%s has no message interrupt: %s.", name.c_str(), reason);
        }
        auto there = false;
        auto resets = false;
        if (bus.valid()) {
          base::rpc::Client functions(executor_, std::move(bus), rpc::PciFunction::kInterfaceId);
          rpc::PciFunction::Client self(functions);
          functions.start();
          there = co_await described(self);
          // One taken as an ended driver left it is not reset, and is not asked to be.
          resets = !reset || co_await resetAll(self, registers, {address, data});
          functions.stop();
          (void)pci_.programOneVector(nullptr, address, data, reason);
        }
        tester_.attachInterrupt(std::move(interrupt), there, resets);
      } catch (const std::exception &thrown) {
        base::logError("%s has no message interrupt: %s.", name.c_str(), thrown.what());
      }
    }

    tester_.attach(std::move(access), registers);
    bound_ = true;

    // Nothing opens the device through the manager; the suite reaches the checks by name.
    auto pair = base::Channel::create();
    provider_ = std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first),
                                                              deviceProvider_);
    provider_->start();
    context.handles.provider = std::move(pair.second);
    context.results().setReset(reset);
    base::logInfo("Took %s: an iommu-testdev%s.", name.c_str(),
                  reset ? "" : ", with the write an ended driver left pending");
    context.reply();
    co_return;
  }

private:
  // Whether the devicetree has a node for the device, and it is the device's own.
  base::Async<bool> described(rpc::PciFunction::Client &self) {
    auto opened = co_await self.nodeRequest().send();
    if (!opened.ok()) {
      co_return false;
    }

    base::rpc::Client transport(executor_, opened.handles.node.take(),
                                rpc::DevicetreeNode::kInterfaceId);
    rpc::DevicetreeNode::Client node(transport);
    transport.start();
    auto request = node.propertyRequest();
    request.setName("compatible");
    auto found = co_await request.send();
    transport.stop();
    if (!found.ok()) {
      co_return false;
    }
    auto value = found.results().getValue();
    co_return std::string(value.begin(), value.end()).c_str() == std::string(kCompatible);
  }

  // Whether the bus resets the device: a write it was armed for is forgotten and its message
  // interrupt is off, and its windows are where they were.
  base::Async<bool> resetAll(rpc::PciFunction::Client &self, volatile uint8_t *registers,
                             pci::Message message) {
    *reinterpret_cast<volatile uint32_t *>(registers + kDoorbell) = kArm;
    auto before = pci_.health(nullptr, message);
    auto armed = before.enabled && Tester::pending(registers);
    auto done = co_await self.resetRequest().send();
    if (!done.ok()) {
      base::logError("The bus did not reset the device: %ld.", static_cast<long>(done.status()));
      co_return false;
    }
    auto after = pci_.health(nullptr, message);
    co_return armed && !after.enabled && after.access && Tester::recognized(registers) &&
        !Tester::pending(registers);
  }

  // Lifecycle calls the manager makes of every bound device; the test device keeps no state across
  // them.
  class Provider final : public rpc::DeviceProvider::Service {
  public:
    base::rpc::Handled connect(ConnectContext context) override {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    base::rpc::Handled suspend(SuspendContext context) override {
      context.reply();
      co_return;
    }

    base::rpc::Handled resume(ResumeContext context) override {
      context.reply();
      co_return;
    }
  };

  base::Executor &executor_;
  Tester &tester_;
  bool bound_ = false;
  pci::Function pci_;
  base::Pageset configurationPages_;
  base::Vmar configurationMapping_;
  base::Pageset registerPages_;
  base::Vmar registerMapping_;
  Provider deviceProvider_;
  std::unique_ptr<rpc::DeviceProvider::Server> provider_;
};

// Answers the Loader for both names: the Device Manager's, and the suite's.
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Driver &driver, Tester &tester)
      : executor_(executor), driver_(driver), tester_(tester) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto client = context.paramHandles.client.take();
    if (std::string_view(context.params().getService().cStr()) == "iommutest") {
      auto server = std::make_unique<rpc::IommuTest::Server>(executor_, std::move(client), tester_);
      server->start();
      checks_.push_back(std::move(server));
    } else {
      auto server =
          std::make_unique<rpc::DriverProvider::Server>(executor_, std::move(client), driver_);
      server->start();
      drivers_.push_back(std::move(server));
    }

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Driver &driver_;
  Tester &tester_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> drivers_;
  std::vector<std::unique_ptr<rpc::IommuTest::Server>> checks_;
};
} // namespace
} // namespace desktop::iommutest

int main(int, char *[], char *[]) {
  using namespace desktop;

  auto provider = base::providerChannel();
  if (!provider.isValid()) {
    base::logWarning("Not started as a service.");
    return 1;
  }

  base::Executor executor;
  if (!executor.valid()) {
    base::logWarning("Could not create an executor.");
    return 1;
  }

  iommutest::Tester tester;
  iommutest::Driver driver(executor, tester);
  iommutest::ProviderImplementation answering(executor, driver, tester);
  rpc::Provider::Server server(executor, base::Channel(provider), answering);
  server.start();
  executor.run();

  base::logError("Executor returned unexpectedly.");
  return 1;
}
