/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Firmware interface for drivers
 *   Desktop Drivers
 **********************************************************/
#include "firmware.h"

#include <base/process.h>
#include <base/rpc/client.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>

namespace desktop::drivers {
base::Async<base::Channel> openFirmware(base::Executor &executor) {
  auto bootstrap = base::bootstrapChannel();
  if (!bootstrap.isValid()) {
    co_return base::Channel();
  }

  base::Channel devices;
  {
    base::rpc::Client transport(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId);
    rpc::ServiceRegistry::Client registry(transport);
    transport.start();

    auto request = registry.openRequest();
    request.setName("devices");
    auto opened = co_await request.send();
    transport.stop();
    if (!opened.ok()) {
      co_return base::Channel();
    }

    devices = base::Channel(base::ChannelRef(opened.handles.service));
  }

  base::rpc::Client transport(executor, devices.handle(), rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client registry(transport);
  transport.start();

  auto request = registry.openRequest();
  request.setName("firmware/0");
  auto opened = co_await request.send();
  transport.stop();
  if (!opened.ok()) {
    co_return base::Channel();
  }

  co_return base::Channel(base::ChannelRef(opened.handles.device));
}
} // namespace desktop::drivers
