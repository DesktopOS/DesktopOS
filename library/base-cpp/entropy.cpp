/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Entropy device client
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/channel.h>
#include <base/entropy.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <entropy.capnp.h>
#include <entropy.rpc.h>
#include <errno.h>
#include <limits.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string.h>

namespace desktop::entropy {
namespace {

base::Task findDevice(base::Executor &executor, ChannelHandle bootstrap, ChannelHandle &found,
                      int &error) {
  base::rpc::Client registryTransport(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId);
  rpc::ServiceRegistry::Client registry(registryTransport);
  registryTransport.start();

  auto opening = registry.openRequest();
  opening.setName("devices");
  auto opened = co_await opening.send();
  if (!opened.ok()) {
    error = ENODEV;
    registryTransport.stop();
    executor.stop();
    co_return;
  }

  base::rpc::Client deviceTransport(executor, opened.handles.service,
                                    rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client devices(deviceTransport);
  deviceTransport.start();

  auto listing = devices.listRequest();
  listing.setClass("entropy");
  auto listed = co_await listing.send();
  if (!listed.ok()) {
    error = EIO;
  } else if (!listed.results().getDevices().size()) {
    error = ENODEV;
  } else {
    auto request = devices.openRequest();
    request.setName(listed.results().getDevices()[0]);
    auto entropy = co_await request.send();
    if (entropy.ok()) {
      found = entropy.handles.device;
      error = 0;
    } else {
      error = ENODEV;
    }
  }

  deviceTransport.stop();
  base::handleClose(opened.handles.service);
  registryTransport.stop();
  executor.stop();
}

base::Task readDevice(base::Executor &executor, rpc::Entropy::Client &entropy, void *buffer,
                      size_t length, int &error) {
  auto *into = static_cast<unsigned char *>(buffer);
  size_t filled = 0;

  while (filled < length) {
    auto count = length - filled;
    if (count > UINT32_MAX) {
      count = UINT32_MAX;
    }

    auto request = entropy.readRequest();
    request.setCount(static_cast<uint32_t>(count));
    auto answer = co_await request.send();
    if (!answer.ok()) {
      error = EIO;
      break;
    }

    auto data = answer.results().getData();
    if (!data.size() || (data.size() > count)) {
      error = EIO;
      break;
    }

    memcpy(into + filled, data.begin(), data.size());
    filled += data.size();
  }

  if (filled == length) {
    error = 0;
  }
  executor.stop();
}

class Source {
public:
  int get(void *buffer, size_t length) {
    if (!length) {
      return 0;
    }
    if (!buffer) {
      return EFAULT;
    }
    if (!reach()) {
      return error_;
    }

    auto error = EIO;
    executor_.spawn(readDevice(executor_, *entropy_, buffer, length, error));
    executor_.run();
    return error;
  }

private:
  bool reach() {
    if (reached_) {
      return entropy_ != nullptr;
    }
    reached_ = true;

    auto bootstrap = base::bootstrapChannel();
    if (!bootstrap.isValid() || !executor_.valid()) {
      error_ = ENOSYS;
      return false;
    }

    ChannelHandle found;
    executor_.spawn(findDevice(executor_, bootstrap, found, error_));
    executor_.run();
    if (!found.isValid()) {
      return false;
    }

    transport_ = std::make_unique<base::rpc::Client>(executor_, found, rpc::Entropy::kInterfaceId);
    transport_->start();
    entropy_ = std::make_unique<rpc::Entropy::Client>(*transport_);
    return true;
  }

  base::Executor executor_;
  bool reached_ = false;
  int error_ = ENODEV;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Entropy::Client> entropy_;
};

Source &source() {
  static Source instance;
  return instance;
}

int getEntropy(void *buffer, size_t length) { return source().get(buffer, length); }

constexpr base::EntropyOperations kOperations = {.get = getEntropy};

struct Install {
  Install() noexcept { base::setEntropyOperations(&kOperations); }
};

const Install kInstalled;
} // namespace
} // namespace desktop::entropy
