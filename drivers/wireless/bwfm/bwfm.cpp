/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Broadcom Wi-Fi of an Apple silicon Mac
 *   Desktop Drivers
 **********************************************************/
#include "../../firmware/node.h"
#include "../../vendorfirmware/vendorfirmware.h"
#include "../bsd/host.h"
#include "../dma.h"
#include "../function.h"
#include "../radio.h"

#include <algorithm>
#include <base/error.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <cerrno>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <pci.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// OpenBSD's driver, if_bwfm_pci.c over bwfm.c, compiled unmodified against the layer.
extern "C" const struct cfattach bwfm_pci_ca;

// OpenBSD's bwfm(4) on a PCI function the Device Manager binds, served through Radio as Iwm's is.
// The card's own firmware runs the radio and joins networks; net80211 keeps the list of them and
// does the key handshake. See drivers/wireless.md#the-bwfm-driver.
namespace desktop::bwfm {
namespace {
// The card's registers, and its memory.
constexpr unsigned kWindows = (1u << 0) | (1u << 2);

// A Mac's IOMMU sees 32 bits of an address.
constexpr uint64_t kDmaLimit = uint64_t{1} << 32;

// The directory OpenBSD looks for a Mac's files in, and that the archive has them in.
constexpr std::string_view kAsked = "apple-bwfm/";
constexpr std::string_view kKept = "brcm/";

// What the driver reads of the card's node in the devicetree.
constexpr const char *kAddress = "local-mac-address";
constexpr const char *kBoard = "brcm,board-type";
constexpr const char *kCalibration = "brcm,cal-blob";

// Found before the driver attaches. The driver asks for its files whenever it starts the card.
drivers::VendorFirmware Files;

int readFirmware(const char *name, void **data, size_t *size) {
  std::string_view asked(name);
  if (!asked.starts_with(kAsked)) {
    return 1;
  }
  auto file = Files.read(std::string(kKept) + std::string(asked.substr(kAsked.size())));
  auto *bytes = file ? bsd_host_allocate(file->size(), 0) : nullptr;
  if (!bytes) {
    // It asks for a file for this very card first, and then for one for the board.
    base::logDebug("No firmware %s.", name);
    return 1;
  }
  std::memcpy(bytes, file->data(), file->size());
  *data = bytes;
  *size = file->size();
  base::logDebug("Firmware %s, %zu bytes.", name, file->size());
  return 0;
}

class Bwfm : public rpc::DriverProvider::Service {
public:
  explicit Bwfm(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    base::Channel transport = context.paramHandles.transport.take();
    base::Interrupt wired = context.paramHandles.interrupt.take();

    // Claimed first, so every exit before attaching closes it.
    auto function = std::make_unique<Function>();
    auto claimed = co_await function->hardware.claim(
        executor_, name, description, base::Pageset(context.paramHandles.registers.release()),
        context.paramHandles.access.take(), context.paramHandles.manager.take(), kWindows,
        wireless::Function::Messages::kMsi);
    if (!claimed || !co_await describe(*function, std::move(transport), name) ||
        !co_await Files.open(executor_, name)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // From here a thread of its own and then the layer's reach the function, so it is kept
    // whatever happens.
    auto *kept = function.release();
    functions_.emplace_back(kept);
    wireless::useDevice(kept->hardware.access);
    kept->hardware.start(name);

    // Attaching loads the firmware and asks it for the address, sleeping on the way.
    ifnet *interface = nullptr;
    co_await wireless::LayerCall(executor_, [kept, &interface] {
      interface = bsd_pci_attach(&kept->hardware.layer, &bwfm_pci_ca, "bwfm0", &kept->softc);
    });
    if (!interface) {
      base::logError("Declining %s: bwfm did not attach.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    kept->radio = std::make_unique<wireless::Radio>(executor_, name, interface);
    if (!kept->radio->attach()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    bsd_host_lock();
    bsd_wlan_set_measures(interface);
    bsd_host_unlock();
    auto &mac = kept->radio->address;
    if (std::all_of(std::begin(mac), std::end(mac), [](uint8_t byte) { return !byte; })) {
      base::logError("Declining %s: its firmware did not start.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto provider = kept->radio->serve();
    base::logInfo("Took %s: Broadcom wireless, address %02x:%02x:%02x:%02x:%02x:%02x, board %s.",
                  name.c_str(), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                  kept->board.c_str());
    context.handles.provider = std::move(provider);
    // The firmware only starts in a card the driver has reset (bwfm_chip_attach).
    context.results().setReset(true);
    context.reply();
  }

private:
  // One card. Never destroyed once its interrupt thread starts.
  struct Function {
    wireless::Function hardware;
    drivers::Properties values;
    std::vector<bsd_property> properties;
    std::string board;
    ::device *softc = nullptr;
    std::unique_ptr<wireless::Radio> radio;
  };

  // Reads what the devicetree says of the card: its address, which the card does not know, and
  // which of the firmware's files are for it.
  base::Async<bool> describe(Function &function, base::Channel channel, const std::string &name) {
    if (!channel.valid()) {
      co_return false;
    }
    base::rpc::Client bus(executor_, std::move(channel), rpc::PciFunction::kInterfaceId);
    rpc::PciFunction::Client self(bus);
    bus.start();
    auto read = co_await drivers::readNode(executor_, self, {kAddress, kBoard, kCalibration});
    bus.stop();
    if (!read) {
      base::logWarning("Declining %s: the devicetree does not describe it.", name.c_str());
      co_return false;
    }

    function.values = std::move(*read);
    for (const auto &[property, value] : function.values) {
      function.properties.push_back({property.c_str(), value.data(), value.size()});
    }
    function.board = drivers::textOf(function.values, kBoard);
    const auto &address = function.values[kAddress];
    if (function.board.empty() ||
        std::all_of(address.begin(), address.end(), [](uint8_t byte) { return !byte; })) {
      base::logWarning("Declining %s: the devicetree gives it no address or board.", name.c_str());
      co_return false;
    }
    function.hardware.layer.properties = function.properties.data();
    function.hardware.layer.property_count = function.properties.size();
    co_return true;
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<Function>> functions_;
};

// Called by the Loader when the Device Manager opens the name this process declares.
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Bwfm &driver)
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
  Bwfm &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::bwfm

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
  bsd_host_set_firmware(bwfm::readFirmware);
  wireless::useDeviceMemory(bwfm::kDmaLimit);
  if (bsd_init() != 0) {
    base::logError("The OpenBSD layer did not start.");
    return 1;
  }

  bwfm::Bwfm driver(executor);
  bwfm::ProviderImplementation answering(executor, driver);
  rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run(wireless::dispatch);

  base::logError("Executor returned unexpectedly.");
  return 1;
}
