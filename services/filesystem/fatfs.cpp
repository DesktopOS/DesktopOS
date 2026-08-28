/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   File system
 *   Desktop Core Program
 **********************************************************/
#include "fatformat.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <coroutine>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/entry.h>
#include <filesystem/volume.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <utility>
#include <vector>
#include <volume.capnp.h>
#include <volume.rpc.h>

// FAT32, read only, over anything that speaks the Block class.
//
// It knows nothing about disks or partitions. It opens "volumes", asks the partition layer for one
// by name, and everything after that is block numbers within it -- which is what the partition
// layer exists to make true, and why a volume speaks Block rather than something of its own.
//
// Almost nothing else is here. Reading a volume, caching its files' pages and answering the page
// faults on them is library/filesystem, which every format shares, and fatformat.cpp is only the
// three questions that library asks. What is left below is opening the volume and saying whether
// this is the format it holds.
namespace desktop::filesystem {
namespace {

class Mounter : public rpc::FileSystem::Service {
public:
  Mounter(base::Executor &executor, ChannelHandle bootstrap)
      : executor_(executor),
        registryTransport_(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId),
        registry_(registryTransport_) {
    registryTransport_.start();
  }

  // Opens the partition layer once, before any caller can ask for a mount.
  base::Task reach() {
    auto request = registry_.openRequest();
    request.setName("volumes");

    auto opened = co_await request.send();
    if (!opened.ok()) {
      desktop::base::logError("The file system could not reach the partition layer: %ld.",
                              static_cast<long>(opened.status()));
    } else {
      volumesTransport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.service,
                                                              rpc::VolumeRegistry::kInterfaceId);
      volumes_ = std::make_unique<rpc::VolumeRegistry::Client>(*volumesTransport_);
      volumesTransport_->start();
    }

    executor_.stop();
  }

  // Whether this is the format `source` holds. Probing is mounting: what a probe reads is the whole
  // of what a mount reads, so what it finds is kept and the mount that follows a successful probe
  // answers out of it.
  base::rpc::Handled probe(ProbeContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);

    context.results().setRecognised(known != nullptr);
    context.results().setLabel(known ? known->volume->label().c_str() : "");
    context.results().setIdentifier(known ? known->volume->identifier().c_str() : "");
    context.reply();
    co_return;
  }

  base::rpc::Handled mount(MountContext context) override {
    std::string wanted = context.params().getSource().cStr();
    const auto *known = co_await reach(wanted);
    if (!known) {
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    // Narrowed to what this mount asked for, and never widened: probing mounted the volume as
    // writable as its device allows, and a caller that wants less says so here. See the note on
    // Volume::restrict.
    if (context.params().getReadOnly()) {
      known->volume->restrict();
    }

    context.results().setLabel(known->volume->label().c_str());
    context.results().setIdentifier(known->volume->identifier().c_str());
    context.results().setReadOnly(known->volume->readOnly());
    context.handles.root = known->volume->serveRoot();
    context.reply();
    co_return;
  }

private:
  struct Mounted {
    std::string name;
    std::unique_ptr<Volume> volume;
  };

  // The volume called `source`, mounted if this is the first time anything asked. Null for one this
  // cannot read, which is the ordinary answer rather than a failure -- it is how a volume is
  // matched to a format.
  //
  // Mounted once and kept, which is what lets the namespace answer a second opening of a mount
  // point by mounting again rather than by giving away the one handle it holds. It is also what
  // makes two openings of one file share a pageset, the cache being the volume's.
  base::Async<const Mounted *> reach(const std::string &source) {
    for (const auto &mounted : mounted_) {
      if (mounted.name == source) {
        co_return &mounted;
      }
    }

    if (!volumes_) {
      co_return nullptr;
    }

    auto request = volumes_->openRequest();
    request.setName(source.c_str());

    auto opened = co_await request.send();
    if (!opened.ok()) {
      // A name the partition layer does not know is the ordinary answer to a probe -- every file
      // system is asked about every source, including the ones that are not volumes at all -- so it
      // is only worth saying something about a volume that is there and would not open.
      if (opened.status() != SystemCallError::kNotFound) {
        desktop::base::logError("Opening the volume %s failed with %ld.", source.c_str(),
                                static_cast<long>(opened.status()));
      }

      co_return nullptr;
    }

    std::unique_ptr<Volume> volume;
    try {
      volume = std::make_unique<Volume>(executor_, std::make_unique<FatFormat>(),
                                        std::make_unique<Reader>(executor_, opened.handles.volume));
    } catch (const std::exception &thrown) {
      desktop::base::logError("Reading %s failed: %s.", source.c_str(), thrown.what());
      co_return nullptr;
    }

    if (!co_await volume->mount()) {
      // Held rather than destroyed: a started rpc::Client is read by a detached coroutine, and a
      // volume this format does not read is rare enough that keeping it costs nothing worth
      // reclaiming.
      retired_.push_back(std::move(volume));
      co_return nullptr;
    }

    desktop::base::logInfo("%s calls itself \"%s\".", source.c_str(), volume->label().c_str());
    mounted_.push_back({source, std::move(volume)});
    co_return &mounted_.back();
  }

  base::Executor &executor_;
  base::rpc::Client registryTransport_;
  rpc::ServiceRegistry::Client registry_;
  std::unique_ptr<base::rpc::Client> volumesTransport_;
  std::unique_ptr<rpc::VolumeRegistry::Client> volumes_;

  std::vector<Mounted> mounted_;
  std::vector<std::unique_ptr<Volume>> retired_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Mounter &mounter)
      : executor_(executor), mounter_(mounter) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server =
        std::make_unique<rpc::FileSystem::Server>(executor_, context.paramHandles.client, mounter_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Mounter &mounter_;
  std::vector<std::unique_ptr<rpc::FileSystem::Server>> callers_;
};
} // namespace
} // namespace desktop::filesystem

int main(int, char *argv[], char *[]) {
  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();

  if (!provider.isValid() || !bootstrap.isValid()) {
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  desktop::filesystem::Mounter mounter(executor, bootstrap);

  try {
    // Reaching the partition layer first and answering afterwards, on the one executor, as the
    // Device Manager and the partition layer both do. The Loader is inside the open() that started
    // this process and is waiting for the connect below, so nothing can ask for a mount until this
    // has somewhere to mount from.
    desktop::filesystem::ProviderImplementation answering(executor, mounter);
    desktop::rpc::Provider::Server server(executor, provider, answering);

    executor.spawn(mounter.reach());
    executor.run();

    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("Could not start: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("The FAT file system's loop ended, which it should not have.");
  return 1;
}
