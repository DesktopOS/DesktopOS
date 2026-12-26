/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Firmware interface for drivers
 *   Desktop Drivers
 **********************************************************/
#include "firmware.h"

#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <algorithm>
#include <array>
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
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}

// The device registry.
base::Async<base::Channel> openRegistry(base::Executor &executor) {
  auto opened = co_await base::openService(executor, "devices");
  if (!opened.ok()) {
    co_return base::Channel();
  }

  co_return opened.handles.service.take();
}

base::Async<base::Channel> open(rpc::DeviceRegistry::Client &registry, const std::string &name) {
  auto request = registry.openRequest();
  request.setName(name.c_str());
  auto opened = co_await request.send();
  if (!opened.ok()) {
    co_return base::Channel();
  }
  co_return opened.handles.device.take();
}

// The UUIDs as AML's ToUUID writes them into a buffer: the first three groups little-endian.
constexpr std::array<uint8_t, 16> kDevicePropertiesUuid = {
    0x14, 0xd8, 0xff, 0xda, 0xba, 0x6e, 0x8c, 0x4d, 0x8a, 0x91, 0xbc, 0x9b, 0xbf, 0x4a, 0xa3, 0x01};
constexpr std::array<uint8_t, 16> kHierarchicalDataUuid = {
    0xe6, 0xe3, 0xb8, 0xdb, 0x86, 0x58, 0xa6, 0x4b, 0x87, 0x95, 0x13, 0x19, 0xf5, 0x2a, 0x96, 0x6b};

bool isUuid(::Value::Reader value, const std::array<uint8_t, 16> &uuid) {
  if (!value.isBuffer() || (value.getBuffer().size() != uuid.size())) {
    return false;
  }
  auto bytes = value.getBuffer();
  return std::equal(bytes.begin(), bytes.end(), uuid.begin());
}
// A _DSD's pairs of a UUID and a package whose meaning it gives, read into `properties`. `path`
// is the device's, which names its children's packages relative to it.
void readPackage(capnp::List<::Value>::Reader top, const std::string &path,
                 DeviceProperties &properties) {
  for (unsigned i = 0; i + 1 < top.size(); i += 2) {
    auto device = isUuid(top[i], kDevicePropertiesUuid);
    auto hierarchical = isUuid(top[i], kHierarchicalDataUuid);
    if ((!device && !hierarchical) || !top[i + 1].isPackage()) {
      continue;
    }

    for (auto entry : top[i + 1].getPackage()) {
      if (!entry.isPackage() || (entry.getPackage().size() != 2) ||
          !entry.getPackage()[0].isString()) {
        continue;
      }
      std::string name = entry.getPackage()[0].getString().cStr();
      auto value = entry.getPackage()[1];
      if (hierarchical) {
        // Firmware puts the child's package beside the _DSD, under the device.
        if (value.isString()) {
          properties.children.emplace_back(name, path + "." + value.getString().cStr());
        }
      } else if (value.isInteger()) {
        properties.integers[name] = value.getInteger();
      } else if (value.isString()) {
        properties.strings[name] = value.getString().cStr();
      }
    }
  }
}
} // namespace

base::Async<DeviceProperties> readProperties(rpc::Acpi::Client &acpi, std::string path) {
  DeviceProperties properties;

  // A device's properties are its _DSD; a child's are the package its parent named.
  for (const auto &object : {path + "._DSD", path}) {
    auto request = acpi.evaluateRequest();
    request.setPath(object.c_str());
    auto answer = co_await request.send();
    if (answer.ok() && answer.results().getResult().isPackage()) {
      readPackage(answer.results().getResult().getPackage(), path, properties);
      break;
    }
  }
  co_return properties;
}

base::Async<base::Channel> openFirmware(base::Executor &executor) {
  auto devices = co_await openRegistry(executor);
  if (!devices.valid()) {
    co_return base::Channel();
  }

  base::rpc::Client transport(executor, std::move(devices), rpc::DeviceRegistry::kInterfaceId);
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

  base::rpc::Client transport(executor, std::move(devices), rpc::DeviceRegistry::kInterfaceId);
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

    timer.setAfter(std::chrono::microseconds(kRetryInterval));
    (void)co_await base::Awaitable(executor, timer.handle());
  }
}

base::Async<base::Channel> openByClass(base::Executor &executor, std::string deviceClass) {
  auto devices = co_await openRegistry(executor);
  if (!devices.valid()) {
    co_return base::Channel();
  }

  base::rpc::Client transport(executor, std::move(devices), rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client registry(transport);
  transport.start();

  base::Channel opened;
  uint64_t generation = 0;
  while (!opened.valid()) {
    auto request = registry.watchRequest();
    request.setClass(deviceClass.c_str());
    request.setGeneration(generation);
    auto watched = co_await request.send();
    if (!watched.ok()) {
      break;
    }
    generation = watched.results().getGeneration();
    for (auto name : watched.results().getDevices()) {
      if (!opened.valid()) {
        opened = co_await open(registry, name.cStr());
      }
    }
  }
  transport.stop();
  co_return opened;
}
} // namespace desktop::drivers
