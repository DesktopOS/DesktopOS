/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Channels a file system serves
 *   Desktop File System Library
 **********************************************************/
#pragma once
#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/server.h>
#include <coroutine>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stdint.h>
#include <utility>
#include <vector>

namespace desktop::filesystem {

// Answers the Loader's Provider.connect for a file system program: each caller, which is VFS, gets
// a FileSystem channel answered by `mounter`. Shared by library/filesystem, ArchiveFs, TmpFs and
// PosixFs.
class FileSystemProvider : public rpc::Provider::Service {
public:
  FileSystemProvider(base::Executor &executor, rpc::FileSystem::Service &mounter)
      : executor_(executor), mounter_(mounter) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::FileSystem::Server>(
        executor_, context.paramHandles.client.take(), mounter_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  rpc::FileSystem::Service &mounter_;
  std::vector<std::unique_ptr<rpc::FileSystem::Server>> callers_;
};

// The channels of one interface that a file system answers from objects of its own, such as the
// Directory and File channels of TmpFs, each answered by its own `Service`. A channel is destroyed
// once its caller has gone and no call on it is still being answered, which is what lets go of
// whatever its service held.
//
// A service with an `end()` member is told when its caller goes, so it can finish calls it has
// parked, before the channel is reaped. Reaping is queued on the executor rather than run from
// Server::onEnded, which runs inside the server's own loop.
//
// Belongs to one executor, and stays where it was made, since its servers hold its address.
template <typename Service, typename Server> class ServedChannels {
public:
  explicit ServedChannels(base::Executor &executor) : executor_(executor) {}

  ServedChannels(const ServedChannels &) = delete;
  ServedChannels &operator=(const ServedChannels &) = delete;

  // Serves `service` on a new channel and returns the caller's end.
  ChannelHandle serve(std::unique_ptr<Service> service) {
    auto pair = base::Channel::create();
    auto channel = pair.second.id();

    auto ending = std::make_unique<Ending>(Ending{this, service.get()});
    auto server = std::make_unique<Server>(executor_, std::move(pair.second), *service);
    server->onEnded(&ServedChannels::ended, ending.get());
    server->start();

    served_.push_back({std::move(service), std::move(ending), std::move(server), channel});
    return pair.first.release();
  }

  // The service answering the channel whose far end reports `peer` as its ChannelInfo.peerId, if
  // its caller is still there. Null for any other channel, and for zero.
  Service *find(uint64_t peer) const {
    for (const auto &served : served_) {
      if (peer && (served.channel == peer) && !served.server->finished()) {
        return served.service.get();
      }
    }

    return nullptr;
  }

private:
  // What Server::onEnded is given, at an address that stays put while served_ grows.
  struct Ending {
    ServedChannels *channels;
    Service *service;
  };

  // The server is declared after its service so it is destroyed first.
  struct Served {
    std::unique_ptr<Service> service;
    std::unique_ptr<Ending> ending;
    std::unique_ptr<Server> server;

    // The object ID of the end served here, which is what the caller's end reports as its peer.
    uint64_t channel = 0;

    // The caller has gone and no call is still being answered, so destroying this is safe.
    bool over() const { return server->finished() && server->idle(); }
  };

  static void ended(void *state) {
    auto &ending = *static_cast<Ending *>(state);
    if constexpr (requires(Service &service) { service.end(); }) {
      ending.service->end();
    }

    if (!ending.channels->reaping_) {
      ending.channels->reaping_ = true;
      ending.channels->executor_.spawn(ending.channels->reap());
    }
  }

  base::Task reap() {
    reaping_ = false;
    std::erase_if(served_, [](const Served &served) { return served.over(); });
    co_return;
  }

  base::Executor &executor_;
  bool reaping_ = false;
  std::vector<Served> served_;
};
} // namespace desktop::filesystem
