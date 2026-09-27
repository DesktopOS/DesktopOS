/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU driver
 *   Desktop Drivers
 **********************************************************/
#include "registers.h"
#include "smu.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// The integrated GPU of Raven-family APUs. So far this identifies the chip, reports the state
// firmware left it in, and asks the SMU what it is running; see README.md for the bring-up plan.
namespace desktop::amdgpu {
namespace {
constexpr size_t kPageSize = 0x1000;

constexpr size_t kVendorId = 0x00;
constexpr size_t kDeviceId = 0x02;
constexpr size_t kRevisionId = 0x08;
constexpr uint16_t kAmd = 0x1002;

// The BAR holding the registers on every soc15 chip. BAR 0 is the frame buffer aperture and BAR 2
// the doorbells.
constexpr unsigned kRegisterBar = 5;

// A strap revision at or above this is a Raven2 part, as in amdgpu's soc15_common_early_init.
constexpr uint32_t kRaven2Revision = 8;

struct Chip {
  uint16_t device;
  const char *name;
  const IpBases *bases;
};

// Device IDs amdgpu gives CHIP_RAVEN, whose variants it tells apart by device ID and strap
// revision.
constexpr Chip kChips[] = {
    {0x15dd, "Raven", &kVega10Bases},
    {0x15d8, "Picasso", &kVega10Bases},
};

size_t alignUp(size_t value, size_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

// A GPU has nothing to open yet but must accept callers, since every bound device is reachable by
// its manager-assigned name.
class Callers : public rpc::DeviceProvider::Service {
public:
  base::rpc::Handled connect(ConnectContext context) override {
    held_.emplace_back(base::ChannelRef(context.paramHandles.client));
    context.reply();
    co_return;
  }

private:
  std::vector<base::Channel> held_;
};

class Driver : public rpc::DriverProvider::Service {
public:
  explicit Driver(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    if (registers_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto description = context.params().getDevice();
    name_ = description.getName().cStr();
    configurationPages_ = base::Pageset(base::PagesetRef(
        context.paramHandles.registers,
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize())));
    told_ = base::Channel(base::ChannelRef(context.paramHandles.manager));
    if (!configurationPages_.valid() || !told_.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    const char *reason = nullptr;
    try {
      auto configuration = mapConfiguration(description);
      if (!identify(configuration, reason) || !(co_await mapRegisters(reason))) {
        base::logWarning("Declining %s: %s.", name_.c_str(), reason);
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      base::logError("Could not attach %s: %s.", name_.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    report();
    querySmu();

    auto pair = base::Channel::create();
    provider_ = std::move(pair.first);
    providerServer_ =
        std::make_unique<rpc::DeviceProvider::Server>(executor_, provider_.handle(), callers_);
    providerServer_->start();
    context.handles.provider = pair.second.release();
    context.reply();
    co_return;
  }

private:
  volatile uint8_t *mapConfiguration(::Device::Reader description) {
    auto extent =
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
    auto rounded = alignUp(extent, kPageSize);
    configurationMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    auto mapped = configurationMapping_.map(
        configurationPages_, rounded, MemoryPermissions::kReadWrite,
        MemoryCache::kStrongUncacheable, 0, configurationMapping_.start());
    return reinterpret_cast<volatile uint8_t *>(mapped) + description.getRegisterOffset();
  }

  bool identify(const volatile uint8_t *configuration, const char *&reason) {
    auto vendor = *reinterpret_cast<const volatile uint16_t *>(configuration + kVendorId);
    device_ = *reinterpret_cast<const volatile uint16_t *>(configuration + kDeviceId);
    pciRevision_ = configuration[kRevisionId];
    if (vendor != kAmd) {
      reason = "not an AMD function";
      return false;
    }

    for (const auto &chip : kChips) {
      if (chip.device == device_) {
        chip_ = &chip;
        return true;
      }
    }

    reason = "no register layout is known for this device";
    return false;
  }

  base::Async<bool> mapRegisters(const char *&reason) {
    base::rpc::Client transport(executor_, told_.handle(), rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(transport);
    transport.start();

    auto request = manager.regionRequest();
    request.setIndex(1 + kRegisterBar);
    auto response = co_await request.send();
    transport.stop();
    if (!response.ok() || !response.results().getSize()) {
      reason = "its register BAR was not published";
      co_return false;
    }

    auto offset = static_cast<size_t>(response.results().getOffset());
    registerSize_ = static_cast<size_t>(response.results().getSize());
    auto rounded = alignUp(offset + registerSize_, kPageSize);
    registerPages_ = base::Pageset(base::PagesetRef(response.handles.pages, rounded));
    registerMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    auto mapped =
        registerMapping_.map(registerPages_, rounded, MemoryPermissions::kReadWrite,
                             MemoryCache::kStrongUncacheable, 0, registerMapping_.start());
    registers_ = reinterpret_cast<volatile uint8_t *>(mapped) + offset;
    mmio_ = Mmio(registers_, registerSize_, *chip_->bases);
    co_return true;
  }

  uint32_t read(const Register &reg) const { return mmio_.read(reg); }

  void dump(const Register &reg) const { base::logInfo("  %-24s %08x", reg.name, read(reg)); }

  // The first messages to the hardware: the SMU's firmware version, the interface it offers the
  // driver, and the graphics clock range, the queries amdgpu starts with. None changes the SMU's
  // state. Synced first, so a hang leaves the lines before it.
  void querySmu() const {
    base::logInfo("Querying the SMU.");
    base::logSync();

    Smu smu(mmio_);
    auto version = smu.send(smu10::kGetSmuVersion);
    if (!version.ok()) {
      base::logError("The SMU did not answer GetSmuVersion: %s (%x).",
                     Smu::describe(version.response), version.response);
      return;
    }

    auto interface = smu.send(smu10::kGetDriverIfVersion);
    auto minimum = smu.send(smu10::kGetMinGfxclkFrequency);
    auto maximum = smu.send(smu10::kGetMaxGfxclkFrequency);
    for (const auto *answer : {&interface, &minimum, &maximum}) {
      if (!answer->ok()) {
        base::logError("The SMU answered a query with %s (%x).", Smu::describe(answer->response),
                       answer->response);
        return;
      }
    }

    base::logInfo("SMU firmware %u.%u.%u, driver interface %u; graphics clock %u-%u MHz.",
                  (version.value >> 24) & 0xff, (version.value >> 16) & 0xff,
                  (version.value >> 8) & 0xff, interface.value, minimum.value, maximum.value);
  }

  // What firmware left: the chip, where its memory is, and whether its engines and the processors
  // it needs for power-up are running.
  void report() const {
    auto strap = read(kRccDev0Epf0Strap0);
    auto revision = (strap & kStrapRevisionMask) >> kStrapRevisionShift;
    auto variant = (revision >= kRaven2Revision) ? "Raven2" : chip_->name;
    base::logInfo("Took %s: %s (%04x, PCI revision %02x, strap revision %u), %llu KiB of "
                  "registers.",
                  name_.c_str(), variant, device_, pciRevision_, revision,
                  static_cast<unsigned long long>(registerSize_ / 1024));

    // The frame buffer's range in the GPU's own address space, and where it is in physical memory.
    // On an APU it is a carve-out of system memory the processor reaches directly.
    auto base = uint64_t{read(kMcVmFbLocationBase) & kFbLocationMask} << kFbLocationShift;
    auto top = uint64_t{read(kMcVmFbLocationTop) & kFbLocationMask} << kFbLocationShift;
    auto physical = uint64_t{read(kGcMcVmFbOffset)} << kFbLocationShift;
    auto megabytes = uint64_t{read(kRccConfigMemsize)};
    auto size = (top >= base) ? top - base + (uint64_t{1} << kFbLocationShift) : 0;
    base::logInfo("Frame buffer: %llu MiB at GPU %llx, physical %llx-%llx%s.",
                  static_cast<unsigned long long>(size >> 20),
                  static_cast<unsigned long long>(base), static_cast<unsigned long long>(physical),
                  static_cast<unsigned long long>(physical + size - 1),
                  (size == (megabytes << 20)) ? "" : " (differs from RCC_CONFIG_MEMSIZE)");

    for (const auto *reg :
         {&kRccConfigMemsize, &kRccDev0Epf0Strap0, &kMcVmFbLocationBase, &kMcVmFbLocationTop,
          &kGcMcVmFbOffset, &kGbAddrConfig, &kGrbmStatus, &kGrbmStatus2, &kCpMeCntl, &kCpMecCntl,
          &kRlcCntl, &kMp0C2pMsg33, &kMp0C2pMsg81, &kMp1C2pMsg90}) {
      dump(*reg);
    }
  }

  base::Executor &executor_;
  std::string name_;
  base::Pageset configurationPages_;
  base::Vmar configurationMapping_;
  base::Pageset registerPages_;
  base::Vmar registerMapping_;
  volatile uint8_t *registers_ = nullptr;
  size_t registerSize_ = 0;
  Mmio mmio_;
  const Chip *chip_ = nullptr;
  uint16_t device_ = 0;
  uint8_t pciRevision_ = 0;
  base::Channel told_;
  base::Channel provider_;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer_;
  Callers callers_;
};

// Called by the Loader when the Device Manager opens the name this process declares.
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Driver &driver)
      : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client, driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Driver &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::amdgpu

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::amdgpu::Driver driver(executor);
  desktop::amdgpu::ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();

  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
