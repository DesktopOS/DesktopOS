/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Firmware interface for drivers
 *   Desktop Drivers
 **********************************************************/
#include "firmware.h"

#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>

namespace desktop::drivers {
namespace {
// How often a device not yet bound is looked for again.
constexpr uint64_t kRetryInterval = 250 * 1000;

uint64_t now() {
  uint64_t seconds = 0;
  uint64_t nanoseconds = 0;
  (void)base::clockGet(kSystemCallClockMonotonic, &seconds, &nanoseconds);
  return seconds * 1000000 + nanoseconds / 1000;
}

// The device registry.
base::Async<base::Channel> openRegistry(base::Executor &executor) {
  auto opened = co_await base::openService(executor, "devices");
  if (!opened.ok()) {
    co_return base::Channel();
  }

  co_return base::Channel(base::ChannelRef(opened.handles.service));
}

base::Async<base::Channel> open(rpc::DeviceRegistry::Client &registry, const std::string &name) {
  auto request = registry.openRequest();
  request.setName(name.c_str());
  auto opened = co_await request.send();
  if (!opened.ok()) {
    co_return base::Channel();
  }
  co_return base::Channel(base::ChannelRef(opened.handles.device));
}
} // namespace

base::Async<base::Channel> openFirmware(base::Executor &executor) {
  auto devices = co_await openRegistry(executor);
  if (!devices.valid()) {
    co_return base::Channel();
  }

  base::rpc::Client transport(executor, devices.handle(), rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client registry(transport);
  transport.start();
  auto firmware = co_await open(registry, "firmware/0");
  transport.stop();
  co_return firmware;
}

base::Async<base::Channel> openByFirmwareName(base::Executor &executor, std::string deviceClass,
                                              std::string firmwareName, uint64_t patience) {
  auto devices = co_await openRegistry(executor);
  if (!devices.valid()) {
    co_return base::Channel();
  }

  base::rpc::Client transport(executor, devices.handle(), rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client registry(transport);
  transport.start();

  auto timer = base::Timer::create();
  auto deadline = now() + patience;
  for (;;) {
    auto request = registry.describeRequest();
    request.setClass(deviceClass.c_str());
    auto described = co_await request.send();
    if (described.ok()) {
      for (auto device : described.results().getDevices()) {
        if (firmwareName == device.getFirmwareName().cStr()) {
          auto opened = co_await open(registry, device.getName().cStr());
          transport.stop();
          co_return opened;
        }
      }
    }

    if (now() >= deadline) {
      transport.stop();
      co_return base::Channel();
    }

    timer.set(kSystemCallTimerRelative, kRetryInterval);
    (void)co_await base::Awaitable(executor, timer.handle());
  }
}
} // namespace desktop::drivers
