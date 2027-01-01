/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Wireless 7000, 8000 and 9000 series
 *   Desktop Drivers
 **********************************************************/
#include "../bsd/bsd.h"
#include "../bsd/host.h"
#include "../dma.h"
#include "../function.h"
#include "../radio.h"
#include "../temperature.h"
#include "beacon.h"
#include "killswitch.h"
#include "power.h"
#include "scan.h"
#include "thermometer.h"
#include "timeouts.h"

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
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <vector>

// OpenBSD's driver, if_iwm.c, compiled unmodified against the layer.
extern "C" const struct cfattach iwm_ca;

// OpenBSD's iwm(4) on a PCI function the Device Manager binds: this claims the function, maps its
// registers, programs its interrupt and hands it to iwm through the layer's PCI calls, then serves
// the interface iwm attached through Radio, as the simulator serves its station. See
// drivers/wireless.md, iwm on the laptop.
namespace desktop::iwm {
namespace {
// Where the firmware is installed, and the files OpenBSD's names stand for. OpenBSD repackages
// linux-firmware's files under its own names; firmware/README.md records where ours came from.
constexpr const char *kFirmwareDirectory = "/Desktop/Firmware/iwlwifi";
constexpr std::array<std::pair<std::string_view, std::string_view>, 1> kFirmware = {{
    {"iwm-9260-46", "iwlwifi-9260-th-b0-jf-b0-46.ucode"},
}};

// iwm addresses descriptors with 36 bits.
constexpr uint64_t kDmaLimit = uint64_t{1} << 36;

// iwm hands net80211 signal levels up from IWM_MIN_DBM (if_iwmreg.h), clipped at IWM_MAX_DBM, -33.
constexpr int16_t kSignalFloor = -100;

int readFirmware(const char *name, void **data, size_t *size) {
  std::string path;
  for (const auto &[openbsd, file] : kFirmware) {
    if (openbsd == name) {
      path = std::string(kFirmwareDirectory) + "/" + std::string(file);
    }
  }
  if (path.empty()) {
    base::logError("iwm asked for firmware %s, which is not installed.", name);
    return 1;
  }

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

class Iwm : public rpc::DriverProvider::Service {
public:
  explicit Iwm(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Channel unused = context.paramHandles.transport.take();
    base::Interrupt wired = context.paramHandles.interrupt.take();

    // Claimed first, so every exit before attaching closes it. iwm's registers are the first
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

    // Attaching loads the firmware and reads the address from the card, sleeping on the way.
    ifnet *interface = nullptr;
    co_await wireless::LayerCall(executor_, [kept, &interface] {
      interface = bsd_pci_attach(&kept->hardware.layer, &iwm_ca, "iwm0", &kept->softc);
    });

    if (kept->softc == nullptr) {
      base::logInfo("Declining %s: iwm does not drive it.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (interface == nullptr) {
      base::logError("Declining %s: iwm did not attach.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    kept->radio = std::make_unique<wireless::Radio>(executor_, name, interface);

    // Waking from suspend clears the MSI-X table, which is in a register window, and the retry
    // timeout iwm_attach cleared, which is past the header; PciBus restores only the header. The
    // timeout is cleared again as iwm_resume does.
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
    bsd_wlan_set_end_scan(interface, iwm_end_scan);
    bsd_wlan_set_limited_scans(interface);

    // After each interrupt the radio's kill switch is passed to the layer, since iwm reads it in
    // its handler.
    auto killed = [kept, interface] {
      bsd_wlan_set_killed(interface, iwm_radio_killed(kept->softc));
    };
    killed();
    kept->hardware.interrupts->after(killed);
    iwm_watch_timeouts(kept->softc);
    iwm_carry_beacon_timing(kept->softc);
    iwm_save_power(kept->softc, base::commandLineOption("wifipm") != "0",
                   base::commandLineOption("wifibf") != "0");
    bsd_host_unlock();
    auto &mac = kept->radio->address;
    if (std::all_of(std::begin(mac), std::end(mac), [](uint8_t byte) { return byte == 0; })) {
      base::logError("Declining %s: iwm did not read the card's address.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    kept->thermometer =
        std::make_unique<wireless::Thermometer>(executor_, *kept->radio, iwm_measure_temperature);
    kept->radio->serveSensors = [kept](base::Channel client) {
      kept->thermometer->serve(std::move(client));
    };

    auto provider = kept->radio->serve();
    base::logInfo("Took %s: Intel wireless, address %02x:%02x:%02x:%02x:%02x:%02x, %s interrupts.",
                  name.c_str(), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                  kept->hardware.pci.usesMsix() ? "MSI-X" : "MSI");
    context.handles.provider = std::move(provider);
    // The address is read only once iwm_preinit has reset the card (iwm_start_hw) and run its init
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
  ProviderImplementation(base::Executor &executor, Iwm &driver)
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
  Iwm &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::iwm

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

  bsd_host_set_log(wireless::logFromLayer);
  bsd_host_set_firmware(iwm::readFirmware);
  wireless::useDeviceMemory(iwm::kDmaLimit);
  if (bsd_init() != 0) {
    base::logError("The OpenBSD layer did not start.");
    return 1;
  }

  iwm::Iwm driver(executor);
  iwm::ProviderImplementation answering(executor, driver);
  rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run(wireless::dispatch);

  base::logError("Executor returned unexpectedly.");
  return 1;
}
