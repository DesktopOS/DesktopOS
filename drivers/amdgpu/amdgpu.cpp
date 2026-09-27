/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU driver
 *   Desktop Drivers
 **********************************************************/
#include "firmware.h"
#include "psp.h"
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
#include <cstring>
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
  // The prefix linux-firmware gives this chip's files.
  const char *firmware;
  const IpBases *bases;
};

// Device IDs amdgpu gives CHIP_RAVEN, whose variants it tells apart by device ID and strap
// revision.
constexpr Chip kChips[] = {
    {0x15dd, "Raven", "raven", &kVega10Bases},
    {0x15d8, "Picasso", "picasso", &kVega10Bases},
};
constexpr Chip kRaven2 = {0x15dd, "Raven2", "raven2", &kVega10Bases};

// The firmware the PSP loads, in the order amdgpu loads it, by linux-firmware's file names. The RLC
// is named separately, since its file depends on the package; see rlcFirmware.
constexpr const char *kFirmwareNames[] = {"asd", "sdma", "ce", "pfp", "me", "mec", "mec2"};

// A Picasso in an AM4 socket takes a different RLC image, which amdgpu's
// gfx_v9_0_init_rlc_microcode recognizes by PCI revision.
bool isAm4Picasso(uint8_t revision) {
  return ((revision >= 0xc8) && (revision <= 0xcf)) || ((revision >= 0xd8) && (revision <= 0xdf));
}

// Where a carve-out's CPU access is checked: far from the firmware framebuffer at its start and the
// region amdgpu gives the PSP at its end.
constexpr uint64_t kCarveOutProbe = 1ull << 30;
constexpr size_t kProbeBytes = 64;

// Where the driver's own structures go in the carve-out. The firmware framebuffer is at its start,
// sized by the screen mode, so they go at the end: the PSP's trusted region in the top 4 MiB, where
// amdgpu places it and aligned to its size as the PSP prefers, and the PSP's ring, fence, command
// buffer and firmware staging buffer in the 4 MiB below.
constexpr uint64_t kTmrSize = 4ull << 20;
constexpr uint64_t kWorkSize = 4ull << 20;
constexpr uint64_t kRingOffset = 0;
constexpr uint64_t kFenceOffset = 0x1000;
constexpr uint64_t kCommandOffset = 0x2000;
constexpr size_t kPspPage = 0x1000;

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
    readFirmware();
    mapCarveOut();
    startPsp();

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

  // Reads and checks the firmware the PSP will load, logging each version. Nothing is loaded yet.
  void readFirmware() {
    std::string prefix = variant().firmware;
    std::vector<std::string> names(std::begin(kFirmwareNames), std::end(kFirmwareNames));
    names.push_back(((prefix == "picasso") && isAm4Picasso(pciRevision_)) ? "rlc_am4" : "rlc");

    std::string versions;
    for (const auto &name : names) {
      auto firmware = Firmware::read(prefix, name);
      if (!firmware.valid()) {
        base::logError("Not using %s: %s.", firmware.path().c_str(), firmware.error().c_str());
        firmware_.clear();
        return;
      }

      char entry[64];
      snprintf(entry, sizeof(entry), "%s%s %x", versions.empty() ? "" : ", ", name.c_str(),
               firmware.version());
      versions += entry;
      firmware_.push_back(std::move(firmware));
    }

    base::logInfo("Firmware from %s: %s.", kFirmwareDirectory, versions.c_str());
  }

  // Maps the frame buffer carve-out write-combining, as amdgpu maps the GPU's memory for the CPU,
  // then checks one write reads back. The check saves and restores what it overwrites, at an offset
  // nothing uses yet; see kCarveOutProbe.
  void mapCarveOut() {
    auto memory = frameBuffer();
    if (memory.size <= kCarveOutProbe + kProbeBytes) {
      base::logError("The carve-out is %llu MiB, too small to check at %llu MiB.",
                     static_cast<unsigned long long>(memory.size >> 20),
                     static_cast<unsigned long long>(kCarveOutProbe >> 20));
      return;
    }

    try {
      carveOutPages_ =
          base::Pageset::createPhysical(base::systemHandle(), memory.physical, memory.size);
      carveOutMapping_ = base::Vmar::reserve(kCurrentAddressSpace, memory.size);
      carveOut_ = reinterpret_cast<volatile uint8_t *>(
          carveOutMapping_.map(carveOutPages_, memory.size, MemoryPermissions::kReadWrite,
                               MemoryCache::kWriteCombining, 0, carveOutMapping_.start()));
    } catch (const std::exception &thrown) {
      base::logError("Could not map the carve-out: %s.", thrown.what());
      return;
    }

    auto *probe = const_cast<uint8_t *>(carveOut_ + kCarveOutProbe);
    uint8_t saved[kProbeBytes];
    uint8_t pattern[kProbeBytes];
    uint8_t back[kProbeBytes];
    for (size_t i = 0; i < kProbeBytes; ++i) {
      pattern[i] = static_cast<uint8_t>(0xa5 ^ i);
    }

    memcpy(saved, probe, kProbeBytes);
    memcpy(probe, pattern, kProbeBytes);
    asm volatile("sfence" ::: "memory");
    memcpy(back, probe, kProbeBytes);
    memcpy(probe, saved, kProbeBytes);
    asm volatile("sfence" ::: "memory");

    base::logInfo("Mapped the %llu MiB carve-out write-combining; a write at %llu MiB %s.",
                  static_cast<unsigned long long>(memory.size >> 20),
                  static_cast<unsigned long long>(kCarveOutProbe >> 20),
                  memcmp(back, pattern, kProbeBytes) ? "did not read back" : "read back");
  }

  // Part of the carve-out, as the CPU, the GPU and physical memory address it.
  CarveOutRange carveOut(uint64_t offset, size_t size) const {
    auto memory = frameBuffer();
    return {carveOut_ + offset, memory.gpu + offset, memory.physical + offset, size};
  }

  // Gives the PSP its ring and reserves its trusted region, the first two things amdgpu asks of it.
  // No firmware is loaded yet. The memory hubs are reported first, since amdgpu programs them
  // before this and this driver does not: every address here is in the frame buffer, which firmware
  // already placed.
  void startPsp() {
    if (!carveOut_) {
      return;
    }

    base::logInfo("Memory hubs as firmware left them:");
    for (const auto *reg :
         {&kGcSystemApertureLow, &kGcSystemApertureHigh, &kGcMxL1TlbCntl, &kGcVmL2Cntl,
          &kGcVmContext0Cntl, &kMmSystemApertureLow, &kMmSystemApertureHigh, &kMmMxL1TlbCntl,
          &kMmVmL2Cntl, &kMmVmContext0Cntl}) {
      dump(*reg);
    }

    auto memory = frameBuffer();
    auto work = memory.size - kTmrSize - kWorkSize;
    Psp psp(mmio_, carveOut(work + kRingOffset, kPspPage), carveOut(work + kFenceOffset, kPspPage),
            carveOut(work + kCommandOffset, kPspPage));

    auto ring = carveOut(work + kRingOffset, kPspPage);
    base::logInfo("Creating the PSP's ring at GPU %llx.",
                  static_cast<unsigned long long>(ring.gpu));
    base::logSync();
    std::string error;
    if (!psp.createRing(error)) {
      base::logError("The PSP did not accept its ring: %s.", error.c_str());
      return;
    }

    auto tmr = carveOut(memory.size - kTmrSize, kTmrSize);
    base::logInfo(
        "The PSP accepted its ring. Reserving %llu MiB at GPU %llx (physical %llx) as its "
        "trusted region.",
        static_cast<unsigned long long>(kTmrSize >> 20), static_cast<unsigned long long>(tmr.gpu),
        static_cast<unsigned long long>(tmr.physical));
    base::logSync();
    auto result = psp.setupTmr(tmr);
    if (!result.completed) {
      base::logError("The PSP did not complete SETUP_TMR; its status reads %x.", result.status);
    } else if (result.status) {
      base::logError("The PSP refused SETUP_TMR with status %x.", result.status);
    } else {
      base::logInfo("The PSP set up its trusted region.");
    }
  }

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
  // The Raven variant, which the strap revision tells apart from the device ID's.
  uint32_t strapRevision() const {
    return (read(kRccDev0Epf0Strap0) & kStrapRevisionMask) >> kStrapRevisionShift;
  }

  const Chip &variant() const { return (strapRevision() >= kRaven2Revision) ? kRaven2 : *chip_; }

  // The frame buffer's range in the GPU's own address space, and where it is in physical memory.
  // On an APU it is a carve-out of system memory the processor reaches directly.
  struct FrameBuffer {
    uint64_t gpu = 0;
    uint64_t physical = 0;
    uint64_t size = 0;
  };

  FrameBuffer frameBuffer() const {
    FrameBuffer found;
    auto base = uint64_t{read(kMcVmFbLocationBase) & kFbLocationMask} << kFbLocationShift;
    auto top = uint64_t{read(kMcVmFbLocationTop) & kFbLocationMask} << kFbLocationShift;
    found.gpu = base;
    found.physical = uint64_t{read(kGcMcVmFbOffset)} << kFbLocationShift;
    found.size = (top >= base) ? top - base + (uint64_t{1} << kFbLocationShift) : 0;
    return found;
  }

  void report() const {
    base::logInfo("Took %s: %s (%04x, PCI revision %02x, strap revision %u), %llu KiB of "
                  "registers.",
                  name_.c_str(), variant().name, device_, pciRevision_, strapRevision(),
                  static_cast<unsigned long long>(registerSize_ / 1024));

    auto memory = frameBuffer();
    auto megabytes = uint64_t{read(kRccConfigMemsize)};
    base::logInfo("Frame buffer: %llu MiB at GPU %llx, physical %llx-%llx%s.",
                  static_cast<unsigned long long>(memory.size >> 20),
                  static_cast<unsigned long long>(memory.gpu),
                  static_cast<unsigned long long>(memory.physical),
                  static_cast<unsigned long long>(memory.physical + memory.size - 1),
                  (memory.size == (megabytes << 20)) ? "" : " (differs from RCC_CONFIG_MEMSIZE)");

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
  std::vector<Firmware> firmware_;
  base::Pageset carveOutPages_;
  base::Vmar carveOutMapping_;
  volatile uint8_t *carveOut_ = nullptr;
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
