/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Broadcom Wi-Fi of an Apple silicon Mac
 *   Desktop Drivers
 **********************************************************/
#include "../bsd/host.h"
#include "../dma.h"
#include "../function.h"
#include "../radio.h"
#include "archive.h"

#include <algorithm>
#include <base/error.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <devicetree.rpc.h>
#include <memory>
#include <pci.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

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

// Where the boot partition has the firmware, and how long to wait for the partition.
constexpr const char *kArchive = "vendorfw/firmware.tar";
constexpr auto kLook = std::chrono::milliseconds(250);
constexpr unsigned kLooks = 120;

// The directory OpenBSD looks for a Mac's files in, and that the archive has them in.
constexpr std::string_view kAsked = "apple-bwfm/";
constexpr std::string_view kKept = "brcm/";

// What the driver reads of the card's node in the devicetree.
constexpr const char *kAddress = "local-mac-address";
constexpr const char *kBoard = "brcm,board-type";
constexpr const char *kCalibration = "brcm,cal-blob";

// The archive, read once before the driver attaches and kept, since the driver loads its firmware
// again whenever it starts the card again.
std::vector<uint8_t> Bytes;
Archive Files;

int readFirmware(const char *name, void **data, size_t *size) {
  std::string_view asked(name);
  if (!asked.starts_with(kAsked)) {
    return 1;
  }
  auto file = Files.find(std::string(kKept) + std::string(asked.substr(kAsked.size())));
  auto *bytes = file.empty() ? nullptr : bsd_host_allocate(file.size(), 0);
  if (!bytes) {
    // It asks for a file for this very card first, and then for one for the board.
    base::logDebug("No firmware %s.", name);
    return 1;
  }
  std::memcpy(bytes, file.data(), file.size());
  *data = bytes;
  *size = file.size();
  base::logDebug("Firmware %s, %zu bytes.", name, file.size());
  return 0;
}

// Reads the archive from `path`. False if there is none there.
bool readArchive(const std::string &path) {
  auto *file = std::fopen(path.c_str(), "rb");
  if (!file) {
    return false;
  }
  std::fseek(file, 0, SEEK_END);
  auto length = std::ftell(file);
  std::fseek(file, 0, SEEK_SET);
  Bytes.resize(length > 0 ? static_cast<size_t>(length) : 0);
  auto whole = std::fread(Bytes.data(), 1, Bytes.size(), file) == Bytes.size();
  std::fclose(file);
  if (!whole || !Files.read(Bytes)) {
    base::logError("%s is damaged.", path.c_str());
    return false;
  }
  base::logInfo("Firmware from %s.", path.c_str());
  return true;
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
        !co_await findFirmware(name)) {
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
    std::vector<std::pair<const char *, std::vector<uint8_t>>> values;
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
    auto opened = co_await self.nodeRequest().send();
    bus.stop();
    if (!opened.ok()) {
      base::logWarning("Declining %s: the devicetree does not describe it.", name.c_str());
      co_return false;
    }

    base::rpc::Client transport(executor_, opened.handles.node.take(),
                                rpc::DevicetreeNode::kInterfaceId);
    rpc::DevicetreeNode::Client node(transport);
    transport.start();
    for (auto property : {kAddress, kBoard, kCalibration}) {
      auto request = node.propertyRequest();
      request.setName(property);
      auto found = co_await request.send();
      if (found.ok() && found.results().getPresent()) {
        auto value = found.results().getValue();
        function.values.emplace_back(property, std::vector<uint8_t>(value.begin(), value.end()));
      }
    }
    transport.stop();

    auto complete = 0;
    for (const auto &[property, value] : function.values) {
      function.properties.push_back({property, value.data(), value.size()});
      if (property == kBoard) {
        function.board.assign(value.begin(), std::find(value.begin(), value.end(), 0));
        complete += !function.board.empty();
      } else if (property == kAddress) {
        complete += std::any_of(value.begin(), value.end(), [](uint8_t byte) { return byte; });
      }
    }
    if (complete != 2) {
      base::logWarning("Declining %s: the devicetree gives it no address or board.", name.c_str());
      co_return false;
    }
    function.hardware.layer.properties = function.properties.data();
    function.hardware.layer.property_count = function.properties.size();
    co_return true;
  }

  // Reads the firmware from a boot partition that has it, which may not be mounted yet.
  base::Async<bool> findFirmware(const std::string &name) {
    if (!Bytes.empty()) {
      co_return true;
    }
    auto opened = co_await base::openService(executor_, "vfs");
    if (!opened.ok()) {
      base::logError("Declining %s: the volumes cannot be listed (%ld).", name.c_str(),
                     static_cast<long>(opened.status()));
      co_return false;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Vfs::kInterfaceId);
    rpc::Vfs::Client vfs(transport);
    transport.start();

    auto timer = base::Timer::create();
    auto found = false;
    for (unsigned looks = 0; !found && (looks < kLooks); ++looks) {
      if (looks) {
        timer.setAfter(kLook);
        (void)co_await base::Awaitable(executor_, timer.handle());
      }
      auto mounts = co_await vfs.mountsRequest().send();
      if (!mounts.ok()) {
        break;
      }
      for (auto mount : mounts.results().getMounts()) {
        found = found || (mount.getBoot() &&
                          readArchive(std::string(mount.getTarget().cStr()) + "/" + kArchive));
      }
    }
    transport.stop();
    if (!found) {
      base::logError("Declining %s: no boot partition has %s.", name.c_str(), kArchive);
    }
    co_return found;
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
