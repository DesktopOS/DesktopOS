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
#include "../function.h"
#include "../radio.h"
#include "../temperature.h"
#include "desktop.h"
#include "sar.h"

#include <algorithm>
#include <array>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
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

// One card. Never destroyed once its interrupt thread starts, since that thread and the layer's
// keep reaching it.
struct Function {
  wireless::Function hardware;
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
    base::Interrupt wired = context.paramHandles.interrupt.take();

    // Claimed first, so every exit before attaching closes it. The driver's registers are the first
    // window.
    auto function = std::make_unique<Function>();
    auto claimed = co_await function->hardware.claim(
        executor_, name, description, base::Pageset(context.paramHandles.registers.release()),
        context.paramHandles.access.take(), context.paramHandles.manager.take(), 1u);
    if (!claimed) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // From here a thread of its own and then the layer's reach the function, so it is kept
    // whatever happens.
    auto *kept = function.release();
    functions_.emplace_back(kept);
    wireless::useDevice(kept->hardware.access);
    kept->hardware.start(name);

    // Before attaching, which starts the firmware and sends it the limits.
    (void)co_await readPlatformSar(executor_);

    // Attaching loads the firmware and reads the address from the card, sleeping on the way.
    ifnet *interface = nullptr;
    co_await wireless::LayerCall(executor_, [kept, &interface] {
      interface = bsd_pci_attach(&kept->hardware.layer, &iwx_ca, "iwlmld0", &kept->softc);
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
    kept->radio->restoreBus = [kept] {
      kept->hardware.configuration[0x41] = 0;
      return kept->hardware.restoreInterrupt();
    };
    if (!kept->radio->attach()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    bsd_host_lock();
    bsd_wlan_set_signal_floor(interface, kSignalFloor);
    bsd_wlan_set_end_scan(interface, iwlmld_end_scan);
    bsd_wlan_set_limited_scans(interface);

    // After each interrupt the radio's kill switch is passed to the layer, since the driver reads
    // it in its handler.
    auto killed = [kept, interface] {
      bsd_wlan_set_killed(interface, iwlmld_radio_killed(kept->softc));
    };
    killed();
    kept->hardware.interrupts->after(killed);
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
                  kept->hardware.pci.usesMsix() ? "MSI-X" : "MSI");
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
