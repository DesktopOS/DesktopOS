/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Wi-Fi 7 on MLD firmware
 *   Desktop Drivers
 **********************************************************/
#include "../../firmware/firmware.h"
#include "../bsd/bsd.h"
#include "../bsd/host.h"
#include "../dma.h"
#include "../radio.h"
#include "../temperature.h"
#include "desktop.h"
#include "sar.h"

#include <algorithm>
#include <array>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/device.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/port.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <pci/pci.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// The driver, if_iwx.c, our fork of OpenBSD's iwx compiled against the layer.
extern "C" const struct cfattach iwx_ca;

// How much the driver logs of its own at the debug level: 1 each step of starting the firmware and
// joining, 2 and more also what moves, 0 none. 1 when this program keeps debug lines, so the steps
// cost nothing unless they are kept; wifidebug= on the boot line sets it outright.
extern "C" int iwx_debug;

// The fork of OpenBSD's iwx(4) for Intel's cards on MLD firmware, on a PCI function the Device
// Manager binds: this claims the function, maps its registers, programs its interrupt and hands it
// to the driver through the layer's PCI calls, then serves the interface it attached through Radio,
// as Iwm does. See drivers/wireless.md#the-iwlmld-driver.
namespace desktop::iwlmld {
namespace {
constexpr size_t kPageSize = 0x1000;

// Where the firmware is installed. The driver asks for linux-firmware's names; firmware/README.md
// records where they came from.
constexpr const char *kFirmwareDirectory = "/Desktop/Firmware/iwlwifi";

// The driver addresses descriptors with 64 bits; 36 is ample and spares checking it.
constexpr uint64_t kDmaLimit = uint64_t{1} << 36;

// The driver hands net80211 signal levels up from IWX_MIN_DBM, -100.
constexpr int16_t kSignalFloor = -100;

// The platform's transmit power limits, set before the driver attaches and read by it after.
iwlmld_sar PlatformSar;

// Reads the limits from the firmware variables the Acpi service passes on, and whether there are
// any. A machine without them has none, and the firmware keeps to its own tables, as under Linux.
base::Async<bool> readPlatformSar(base::Executor &executor) {
  auto channel = co_await drivers::openFirmware(executor);
  if (!channel.valid()) {
    base::logInfo("No firmware to read transmit power limits from.");
    co_return false;
  }

  base::rpc::Client transport(executor, std::move(channel), rpc::Acpi::kInterfaceId);
  rpc::Acpi::Client firmware(transport);
  transport.start();

  auto read = [&](const char *name, auto decode) -> base::Async<bool> {
    auto request = firmware.variableRequest();
    request.setName(name);
    request.setVendor(kWlanVariables);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return false;
    }
    auto value = answer.results().getValue();
    if (const char *refused = decode(value.begin(), value.size(), PlatformSar)) {
      base::logWarning("Not using %s: %s.", name, refused);
      co_return false;
    }
    co_return true;
  };
  auto limited = co_await read(kSarVariable, readSarTable) && PlatformSar.limited;
  auto offset = limited && co_await read(kGeoVariable, readGeoTable);
  transport.stop();

  if (!limited) {
    base::logInfo("The platform sets no transmit power limits.");
  } else if (!offset) {
    base::logInfo("The platform limits transmit power (%s).", kSarVariable);
  } else {
    base::logInfo("The platform limits transmit power (%s), in %u geographic profiles (%s).",
                  kSarVariable, PlatformSar.geo_profiles, kGeoVariable);
  }
  co_return limited;
}

int readFirmware(const char *name, void **data, size_t *size) {
  if (std::strchr(name, '/') != nullptr) {
    base::logError("iwlmld asked for firmware %s, which names a directory.", name);
    return 1;
  }
  auto path = std::string(kFirmwareDirectory) + "/" + name;
  auto *file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) {
    base::logError("Could not open %s: %s.", path.c_str(), std::strerror(errno));
    return 1;
  }
  std::fseek(file, 0, SEEK_END);
  auto length = std::ftell(file);
  std::fseek(file, 0, SEEK_SET);
  auto *bytes = length > 0 ? bsd_host_allocate(static_cast<size_t>(length), 0) : nullptr;
  if (bytes == nullptr ||
      std::fread(bytes, 1, static_cast<size_t>(length), file) != static_cast<size_t>(length)) {
    base::logError("Could not read %s.", path.c_str());
    bsd_host_free(bytes);
    std::fclose(file);
    return 1;
  }
  std::fclose(file);
  *data = bytes;
  *size = static_cast<size_t>(length);
  return 0;
}

// Runs the driver's interrupt handler on a thread of its own, for each message the function sends.
// Not on the executor, which must never wait on the kernel lock for long, and not on the layer's
// threads, which sleep in firmware commands waiting for what the handler wakes.
//
// The interrupt is acknowledged before the handler runs. The driver masks the function's
// interrupts as it starts and unmasks them as it finishes, so a message sent after that must count
// as a new one; an acknowledgment after the handler could consume it, and nothing would ever unmask
// again.
//
// After each, the radio's kill switch is passed to the layer, since the driver reads it in its
// handler.
class Interrupts {
public:
  Interrupts(base::Interrupt interrupt, bsd_pci &pci)
      : interrupt_(std::move(interrupt)), pci_(pci), port_(base::Port::create()) {}

  void start(const std::string &name) {
    // Edge-triggered: a level binding would be offered again as each packet was taken, before the
    // thread acknowledges, and run the handler a second time for nothing. The acknowledgment
    // discards anything that arrived before the binding, which would otherwise leave the signal set
    // and nothing after it reported. No handler is established until the function is attached.
    interrupt_.waitAsync(port_.handle(), kInterruptKey, kSignalReady, kWaitEdge);
    interrupt_.acknowledge();
    std::thread([this, name] { run(name); }).detach();
  }

  // Once the driver has attached its interface. Holding the kernel lock.
  void attached(::device *softc, ifnet *interface) {
    softc_ = softc;
    interface_ = interface;
    bsd_wlan_set_killed(interface_, iwlmld_radio_killed(softc_));
  }

private:
  static constexpr uintptr_t kInterruptKey = 1;

  void run(const std::string &name) {
    for (;;) {
      auto packet = port_.wait();
      if (packet.status != static_cast<int32_t>(SystemCallError::kSuccess)) {
        base::logError("Waiting for %s's interrupt failed (%d).", name.c_str(), packet.status);
        return;
      }
      interrupt_.acknowledge();
      bsd_host_lock();
      bsd_pci_interrupt(&pci_);
      if (interface_ != nullptr) {
        bsd_wlan_set_killed(interface_, iwlmld_radio_killed(softc_));
      }
      bsd_host_unlock();
    }
  }

  base::Interrupt interrupt_;
  bsd_pci &pci_;
  base::Port port_;

  // Set under the kernel lock, and read under it.
  ::device *softc_ = nullptr;
  ifnet *interface_ = nullptr;
};

// One function and what the layer and Radio hold of it. Never destroyed once its interrupt thread
// starts, since that thread and the layer's keep reaching it.
struct Function {
  // The kernel's record of the function, through which its message interrupt and DMA memory are
  // allocated.
  base::Device access;

  base::Pageset configurationPages;
  base::Vmar configurationMapping;
  volatile uint8_t *configuration = nullptr;
  pci::Function pci;

  std::vector<base::Pageset> regions;
  std::vector<base::Vmar> regionMappings;
  volatile uint8_t *bars[6] = {};

  bsd_pci layer = {};
  std::unique_ptr<Interrupts> interrupts;
  ::device *softc = nullptr;
  std::unique_ptr<wireless::Radio> radio;
  std::unique_ptr<wireless::Thermometer> thermometer;
};

class Iwlmld : public rpc::DriverProvider::Service {
public:
  explicit Iwlmld(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Channel unused = context.paramHandles.transport.take();
    base::Channel told = context.paramHandles.manager.take();
    base::Interrupt wired = context.paramHandles.interrupt.take();

    // Claimed first, so every exit before attaching closes them.
    auto function = std::make_unique<Function>();
    auto extent =
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
    function->configurationPages = base::Pageset(context.paramHandles.registers.release());
    function->access = context.paramHandles.access.take();
    if (!function->access.valid() || description.getRegisterSize() < 0x1000) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    try {
      auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);
      function->configurationMapping = base::Vmar::reserve(kCurrentAddressSpace, rounded);
      function->configuration =
          reinterpret_cast<volatile uint8_t *>(function->configurationMapping.map(
              function->configurationPages, rounded, MemoryPermissions::kReadWrite,
              MemoryCache::kStrongUncacheable, 0, function->configurationMapping.start())) +
          description.getRegisterOffset();
      function->pci.probe(function->configuration);
    } catch (const std::exception &thrown) {
      base::logError("Could not map %s: %s.", name.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    base::rpc::Client transport(executor_, std::move(told), rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(transport);
    transport.start();

    // The driver's registers are the first window; the MSI-X table may be in another.
    auto needed = function->pci.neededRegisters() | 1u;
    for (unsigned bar = 0; bar < 6; ++bar) {
      if (!(needed & (1u << bar))) {
        continue;
      }

      auto request = manager.regionRequest();
      request.setIndex(1 + bar);
      auto response = co_await request.send();
      if (!response.ok()) {
        base::logWarning("Declining %s: register window %u is missing.", name.c_str(), bar);
        context.fail(SystemCallError::kNotFound);
        co_return;
      }

      try {
        auto offset = static_cast<size_t>(response.results().getOffset());
        auto size = static_cast<size_t>(response.results().getSize());
        auto rounded = (offset + size + kPageSize - 1) & ~(kPageSize - 1);
        function->regions.emplace_back(response.handles.pages.release());
        function->regionMappings.push_back(base::Vmar::reserve(kCurrentAddressSpace, rounded));
        auto mapped = function->regionMappings.back().map(
            function->regions.back(), rounded, MemoryPermissions::kReadWrite,
            MemoryCache::kStrongUncacheable, 0, function->regionMappings.back().start());
        function->bars[bar] = reinterpret_cast<volatile uint8_t *>(mapped) + offset;
        function->layer.windows[bar] = function->bars[bar];
        function->layer.window_sizes[bar] = size;
      } catch (const std::exception &thrown) {
        base::logError("Could not map %s's register window %u: %s.", name.c_str(), bar,
                       thrown.what());
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    }

    base::Interrupt interrupt;
    uint64_t messageAddress = 0;
    uint32_t messageData = 0;
    try {
      interrupt = base::InterruptRef::createMessage(function->access, messageAddress, messageData);
    } catch (const std::exception &thrown) {
      base::logWarning("Declining %s: it has no message interrupt (%s).", name.c_str(),
                       thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    const char *reason = nullptr;
    if (!function->pci.programOneVector(function->bars, messageAddress, messageData, reason)) {
      base::logWarning("Declining %s: %s.", name.c_str(), reason ? reason : "no message interrupt");
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    transport.stop();

    // From here a thread of its own and then the layer's reach the function, so it is kept
    // whatever happens.
    auto *kept = function.release();
    functions_.emplace_back(kept);
    wireless::useDevice(kept->access);
    kept->layer.configuration = kept->configuration;
    kept->layer.interrupt = kept->pci.usesMsix() ? BSD_PCI_MSIX : BSD_PCI_MSI;
    kept->interrupts = std::make_unique<Interrupts>(std::move(interrupt), kept->layer);
    kept->interrupts->start(name);

    // Before attaching, which starts the firmware and sends it the limits.
    (void)co_await readPlatformSar(executor_);

    // Attaching loads the firmware and reads the address from the card, sleeping on the way.
    ifnet *interface = nullptr;
    co_await wireless::LayerCall(executor_, [kept, &interface] {
      interface = bsd_pci_attach(&kept->layer, &iwx_ca, "iwlmld0", &kept->softc);
    });

    if (kept->softc == nullptr) {
      base::logInfo("Declining %s: iwlmld does not drive it.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (interface == nullptr) {
      base::logError("Declining %s: iwlmld did not attach.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    kept->radio = std::make_unique<wireless::Radio>(executor_, name, interface);

    // Waking from suspend clears the MSI-X table, which is in a register window, and the retry
    // timeout iwx_attach cleared, which is past the header; PciBus restores only the header. The
    // timeout is cleared again as iwx_resume does.
    kept->radio->restoreBus = [kept, messageAddress, messageData] {
      kept->configuration[0x41] = 0;
      const char *reason = nullptr;
      return kept->pci.programOneVector(kept->bars, messageAddress, messageData, reason);
    };
    if (!kept->radio->attach()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    bsd_host_lock();
    bsd_wlan_set_signal_floor(interface, kSignalFloor);
    bsd_wlan_set_end_scan(interface, iwlmld_end_scan);
    bsd_wlan_set_limited_scans(interface);
    kept->interrupts->attached(kept->softc, interface);
    bsd_host_unlock();
    auto &mac = kept->radio->address;
    if (std::all_of(std::begin(mac), std::end(mac), [](uint8_t byte) { return byte == 0; })) {
      base::logError("Declining %s: iwlmld did not read the card's address.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    kept->thermometer = std::make_unique<wireless::Thermometer>(executor_, *kept->radio,
                                                                iwlmld_measure_temperature);
    kept->radio->serveSensors = [kept](base::Channel client) {
      kept->thermometer->serve(std::move(client));
    };

    auto provider = kept->radio->serve();
    base::logInfo("Took %s: Intel wireless, address %02x:%02x:%02x:%02x:%02x:%02x, %s interrupts.",
                  name.c_str(), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                  kept->pci.usesMsix() ? "MSI-X" : "MSI");
    context.handles.provider = std::move(provider);
    // The address is read only once iwx_preinit has reset the card (iwx_start_hw) and run its
    // firmware, so a card that got this far was reset.
    context.results().setReset(true);
    context.results().initPresents(1).set(0, "sensors");
    context.reply();
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<Function>> functions_;
};

// Called by the Loader when the Device Manager opens the name this process declares.
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Iwlmld &driver)
      : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Iwlmld &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::iwlmld

const iwlmld_sar *iwlmld_platform_sar() { return &desktop::iwlmld::PlatformSar; }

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

  iwx_debug = base::logEnabled(base::LogLevel::kDebug) ? 1 : 0;
  if (auto debug = base::commandLineOption("wifidebug")) {
    iwx_debug = std::atoi(debug->c_str());
  }
  if (auto he = base::commandLineOption("wifiax")) {
    iwlmld_he = std::atoi(he->c_str());
  }
  bsd_host_set_log(wireless::logFromLayer);
  bsd_host_set_firmware(iwlmld::readFirmware);
  wireless::useDeviceMemory(iwlmld::kDmaLimit);
  if (bsd_init() != 0) {
    base::logError("The OpenBSD layer did not start.");
    return 1;
  }

  iwlmld::Iwlmld driver(executor);
  iwlmld::ProviderImplementation answering(executor, driver);
  rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run(wireless::dispatch);

  base::logError("Executor returned unexpectedly.");
  return 1;
}
