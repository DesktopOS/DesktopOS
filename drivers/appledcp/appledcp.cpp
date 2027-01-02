/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Driver of a Mac's displays
 *   Desktop Drivers
 **********************************************************/
#include "engine.h"
#include "hdmi.h"
#include "panel.h"
#include "screen.h"

#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <devicetree.capnp.h>
#include <devicetree.rpc.h>
#include <display.rpc.h>
#include <exception>
#include <memory>
#include <optional>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <vector>

// The displays of a MacBook Pro with an M1 Pro: the built-in one and what is plugged into its HDMI
// port. A coprocessor of its own drives each: it lights the display and shows each frame at a
// vertical update. Both are outputs of one display device. See
// drivers/README.md#a-macs-built-in-display.
namespace desktop::apple_dcp {
namespace {
// The firmware whose calls messages.h has, as the boot loader gives its version.
constexpr uint32_t kFirmware[] = {13, 5, 0};

// The coprocessor of the HDMI port.
constexpr std::string_view kExternal = "dt:apple,t6000-dcpext";
} // namespace

// A coprocessor as a device. The built-in display's is the one the displays are opened through.
class Provider final : public rpc::DeviceProvider::Service {
public:
  Provider(base::Executor &executor, base::Channel channel, Displays *displays)
      : displays_(displays), server_(executor, std::move(channel), *this) {
    server_.start();
  }

  base::rpc::Handled connect(ConnectContext context) override {
    if (!displays_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    displays_->serve(context.paramHandles.client.take());
    context.reply();
    co_return;
  }

  // The coprocessor would have to be started again after the machine slept with its power off.
  base::rpc::Handled suspend(SuspendContext context) override {
    if (!context.params().getIdle()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.results().setKeepsPower(true);
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    context.reply();
    co_return;
  }

private:
  Displays *displays_;
  rpc::DeviceProvider::Server server_;
};

class Driver final : public rpc::DriverProvider::Service, public rpc::Provider::Service {
public:
  explicit Driver(base::Executor &executor) : executor_(executor), displays_(executor) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto caller = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), *this);
    caller->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  // Declines a built-in display it cannot drive, whose picture the boot loader's screen still is.
  // The HDMI port is started after this has answered, since nothing waits for it.
  base::rpc::Handled bind(BindContext context) override {
    auto device = context.params().getDevice();
    std::string name = device.getName().cStr();
    auto identifiers = device.getIdentifiers();
    auto external = std::any_of(identifiers.begin(), identifiers.end(),
                                [](auto each) { return kExternal == each.cStr(); });
    std::string reason = "it arrived without what it needs";
    auto taken = false;
    try {
      auto &attached = *attached_.emplace_back(std::make_unique<Attached>());
      if (auto engine = co_await attach(context, attached, external, reason)) {
        taken = external ? startPort(name, attached, std::move(engine))
                         : co_await startPanel(name, attached, std::move(engine), reason);
      }
    } catch (const std::exception &thrown) {
      reason = thrown.what();
    }
    if (!taken) {
      base::logError("Could not take %s: %s.", name.c_str(), reason.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto pair = base::Channel::create();
    providers_.push_back(std::make_unique<Provider>(executor_, std::move(pair.first),
                                                    external ? nullptr : &displays_));
    context.handles.provider = std::move(pair.second);
    context.results().setPart(external);
    context.reply();
    co_return;
  }

private:
  // A coprocessor and what it uses, which has to outlast one that does not start, since it may
  // still use it.
  struct Attached {
    base::Device device;
    std::unique_ptr<base::rpc::Client> nodeTransport;
    std::unique_ptr<base::rpc::Client> managerTransport;
    std::unique_ptr<rpc::DevicetreeNode::Client> node;
    std::unique_ptr<rpc::DeviceManager::Client> manager;
    std::unique_ptr<Engine> engine;
    std::unique_ptr<Screen> screen;
    std::unique_ptr<HdmiPort> port;
  };

  static base::Async<std::optional<std::vector<uint32_t>>> cells(rpc::DevicetreeNode::Client &node,
                                                                 const char *name) {
    auto request = node.propertyRequest();
    request.setName(name);
    auto answer = co_await request.send();
    if (!answer.ok() || !answer.results().getPresent()) {
      co_return std::nullopt;
    }
    std::vector<uint32_t> found;
    auto bytes = answer.results().getValue();
    for (size_t at = 0; at + sizeof(uint32_t) <= bytes.size(); at += sizeof(uint32_t)) {
      uint32_t cell = 0;
      std::memcpy(&cell, bytes.begin() + at, sizeof(cell));
      found.push_back(__builtin_bswap32(cell));
    }
    co_return found;
  }

  base::Async<std::unique_ptr<Engine>> attach(BindContext &context, Attached &kept, bool external,
                                              std::string &reason) {
    auto device = context.params().getDevice();
    kept.device = context.paramHandles.access.take();
    base::Channel nodeEnd = context.paramHandles.transport.take();
    base::Channel managerEnd = context.paramHandles.manager.take();
    if (!kept.device.valid() || !nodeEnd.valid() || !managerEnd.valid()) {
      co_return nullptr;
    }
    kept.nodeTransport = std::make_unique<base::rpc::Client>(executor_, std::move(nodeEnd),
                                                             rpc::DevicetreeNode::kInterfaceId);
    kept.managerTransport = std::make_unique<base::rpc::Client>(executor_, std::move(managerEnd),
                                                                rpc::DeviceManager::kInterfaceId);
    kept.node = std::make_unique<rpc::DevicetreeNode::Client>(*kept.nodeTransport);
    kept.manager = std::make_unique<rpc::DeviceManager::Client>(*kept.managerTransport);
    auto &node = *kept.node;
    kept.nodeTransport->start();
    kept.managerTransport->start();

    auto firmware = co_await cells(node, "apple,firmware-compat");
    if (!firmware || !std::equal(firmware->begin(), firmware->end(), std::begin(kFirmware),
                                 std::end(kFirmware))) {
      reason = "its firmware is not one this knows";
      co_return nullptr;
    }

    Description description;
    description.name = device.getName().cStr();
    description.external = external;

    // The window after the coprocessor's own on are the display's, up to its mailbox's. The last is
    // where it writes what it needs of memory, of which it is told the place.
    auto mailboxRequest = node.companionRequest();
    mailboxRequest.setProperty("mboxes");
    auto mailboxAt = co_await mailboxRequest.send();
    auto scratchRequest = node.companionRequest();
    scratchRequest.setProperty("apple,bw-scratch");
    auto scratchAt = co_await scratchRequest.send();
    auto scratch = co_await cells(node, "apple,bw-scratch");
    auto registers = device.getRegisters();
    if (!mailboxAt.ok() || !scratchAt.ok() || !scratch || (scratch->size() != 4) ||
        (mailboxAt.results().getRegion() > registers.size()) ||
        (scratchAt.results().getRegion() + (*scratch)[1] >= registers.size())) {
      co_return nullptr;
    }
    for (uint32_t i = 1; i < mailboxAt.results().getRegion(); ++i) {
      description.windows.push_back({registers[i].getAddress(), registers[i].getSize()});
    }
    auto place = registers[scratchAt.results().getRegion() + (*scratch)[1]];
    description.windows.push_back({place.getAddress(), place.getSize()});
    description.scratch = place.getAddress() + (*scratch)[3];

    auto clock = node.clockRequest();
    clock.setIndex(0);
    auto rate = co_await clock.send();
    auto powered = co_await node.powerOnRequest().send();
    auto mailbox = co_await rtkit::companion(node, *kept.manager, "mboxes");
    if (!rate.ok() || !powered.ok() || !mailbox) {
      co_return nullptr;
    }
    description.clock = rate.results().getHertz();

    co_return std::make_unique<Engine>(executor_, std::move(description), kept.device.duplicate(),
                                       std::move(*mailbox));
  }

  // The EDID of the panel the coprocessor called `name` has, or nothing if its size is not known.
  base::Async<std::vector<uint8_t>> describePanel(const std::string &name,
                                                  rpc::DevicetreeNode::Client &node) {
    auto request = node.childRequest();
    request.setName((name + "/panel").c_str());
    auto opened = co_await request.send();
    if (!opened.ok()) {
      co_return {};
    }
    base::rpc::Client transport(executor_, opened.handles.node.take(),
                                rpc::DevicetreeNode::kInterfaceId);
    transport.start();
    rpc::DevicetreeNode::Client panel(transport);
    auto width = co_await cells(panel, "width-mm");
    auto height = co_await cells(panel, "height-mm");
    if (!width || width->empty() || !height || height->empty()) {
      co_return {};
    }
    auto edid = panelEdid(width->front(), height->front());
    co_return std::vector<uint8_t>(edid.begin(), edid.end());
  }

  // The screen would stay as it is for good if its coprocessor was lost, and the machine restarts
  // for a display that is.
  base::Async<bool> startPanel(const std::string &name, Attached &kept,
                               std::unique_ptr<Engine> engine, std::string &reason) {
    auto &running = *(kept.engine = std::move(engine));
    auto beside = co_await cells(*kept.node, "apple,notch-height");
    auto edid = co_await describePanel(name, *kept.node);
    auto started = co_await running.wake() && co_await running.start();
    if (started && running.modes().empty()) {
      reason = "it has no mode";
      co_return false;
    }
    auto mode = started ? running.modes().front() : Mode();
    if (mode.refreshMillihertz == kFastestRefresh) {
      mode.minimumRefreshMillihertz = kSlowestRefresh;
    }
    if (!started || !co_await running.turnOn(mode)) {
      reason = running.failure();
      co_return false;
    }
    Rectangle camera;
    if (beside && !beside->empty() && beside->front() && (mode.height > kCameraHeight) &&
        (mode.width > kCameraWidth)) {
      camera = {(mode.width - kCameraWidth) / 2, 0, kCameraWidth, kCameraHeight};
    }
    base::logInfo("Took %s: %ux%u at %u mHz and down to %u, of %zu modes, with %u rows beside its "
                  "camera, at %u cd/m2.",
                  name.c_str(), mode.width, mode.height, mode.refreshMillihertz,
                  mode.minimumRefreshMillihertz, running.modes().size(), camera.height,
                  running.nits().value_or(0));
    kept.screen = std::make_unique<Screen>(executor_, running, kept.device.duplicate(),
                                           Connector{.identifier = 0,
                                                     .name = "eDP",
                                                     .builtIn = true,
                                                     .camera = camera,
                                                     .width = mode.width,
                                                     .height = mode.height});
    kept.screen->connect({mode}, std::move(edid));
    kept.screen->alreadyOn(kept.screen->modes().front());
    displays_.add(*kept.screen);
    running.onFailure([this] { executor_.stop(); });
    co_return true;
  }

  bool startPort(const std::string &name, Attached &kept, std::unique_ptr<Engine> engine) {
    kept.port = std::make_unique<HdmiPort>(executor_, name, *kept.node, *kept.manager,
                                           kept.device.duplicate(), std::move(engine), displays_);
    executor_.spawn(kept.port->run());
    return true;
  }

  base::Executor &executor_;
  Displays displays_;
  std::vector<std::unique_ptr<Attached>> attached_;
  std::vector<std::unique_ptr<Provider>> providers_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::apple_dcp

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

  desktop::apple_dcp::Driver driver(executor);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), driver);
  server.start();
  executor.run();
  desktop::base::logError("The display is lost, which ends its driver.");
  return 1;
}
