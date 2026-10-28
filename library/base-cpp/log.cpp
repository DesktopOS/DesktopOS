/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Logging over a channel
 *   Desktop C++ Base Library
 **********************************************************/
#include <atomic>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <logger.capnp.h>
#include <logger.rpc.h>
#include <memory>
#include <mutex>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>

// The part of logging that needs a channel.
//
// libbase is below the RPC stack, so this installs itself into the table in <base/log.h> from a
// static constructor, as files.cpp does for files.
//
// Unlike files, falling back is not a failure: a program that cannot reach the Logger still logs to
// the kernel's debug port. So anything below may give up, losing only the routing, and a program
// for which the port is right can say so with logToDebugPort. A Logger that ended is opened again,
// which starts it again; see library/loader.md#when-a-service-ends.
namespace desktop::log {
namespace {

::Level schemaLevel(base::LogLevel level) {
  // The two enumerations are in the same order by design.
  return static_cast<::Level>(static_cast<uint32_t>(level));
}

// Everything this process holds for logging.
//
// Uses its own executor and port rather than the program's: log calls happen anywhere, including
// inside a service's request handler, so each message must be sent immediately, and a separate port
// keeps this from taking work away from a program's own executor.
class Logging {
public:
  bool reach() {
    if (reached_ && !(transport_ && base::connectionLost(*transport_))) {
      return client_ != nullptr;
    }

    // Opened again once the Logger has ended, but not after an open failed: a Logger that could not
    // be opened once is not asked on every line. The old client's reader ends when the executor
    // next runs, which the open below does.
    client_.reset();
    transport_.reset();
    reached_ = true;

    if (!base::bootstrapChannel().isValid() || !executor_.valid()) {
      return false;
    }

    base::Channel service;
    executor_.spawn(open(executor_, service));
    executor_.run();

    if (!service.valid()) {
      return false;
    }

    transport_ = std::make_unique<base::rpc::Client>(executor_, std::move(service),
                                                     rpc::Logger::kInterfaceId);
    client_ = std::make_unique<rpc::Logger::Client>(*transport_);
    transport_->start();
    return true;
  }

  void write(base::LogLevel level, const char *tag, const char *message, size_t length) {
    std::lock_guard lock(mutex_);
    if (sending_) {
      return;
    }

    if (!reach()) {
      base::logToPort(level, tag, message, length);
      return;
    }

    // A log call from inside this library's own machinery would send a message in order to send a
    // message. Nothing here logs today, but the RPC stack might, and the resulting recursion would
    // be undiagnosable.
    sending_ = true;

    auto request = client_->writeRequest();
    request.setLevel(schemaLevel(level));
    request.setTag(tag ? tag : "?");
    request.setMessage(capnp::Text::Reader(message, length));

    // One-way, so the result only says whether the message was written or kept for a full channel;
    // past the outbox's limits for kept messages this line is dropped. That is the trade $oneWay
    // makes. A line the Logger can no longer take, having ended since the check above, goes to the
    // port.
    if (request.send() == SystemCallError::kPeerClosed) {
      base::logToPort(level, tag, message, length);
    }

    sending_ = false;
  }

  // One round trip on the channel the lines went down. The Logger handles a channel's messages in
  // order, so its answer comes after every earlier line is written and, on a boot keeping its log,
  // stored.
  void sync() {
    std::lock_guard lock(mutex_);
    if (sending_ || !reach()) {
      return;
    }

    sending_ = true;
    executor_.spawn(syncing(executor_, *client_));
    executor_.run();
    sending_ = false;
  }

  // Answered here for every tag, since the Logger keeps or drops a program's lines by the program's
  // level whatever they are tagged; see Logger.write.
  bool enabled(base::LogLevel level) {
    // Read on every line, so without the lock: the slot is found once and never moves.
    const auto *slot = slot_.load(std::memory_order_acquire);
    if (!slot) {
      slot = find();
    }

    return level >= static_cast<base::LogLevel>(__atomic_load_n(slot, __ATOMIC_RELAXED));
  }

private:
  static base::Task open(base::Executor &executor, base::Channel &found) {
    auto opened = co_await base::openService(executor, "logger");
    if (opened.ok()) {
      found = opened.handles.service.take();
    }

    executor.stop();
  }

  static base::Task syncing(base::Executor &executor, rpc::Logger::Client &logger) {
    co_await logger.syncRequest().send();
    executor.stop();
  }

  // Where this program's level is kept, asked of the Logger once.
  //
  // Normally a byte in the page the Logger publishes levels in, which it rewrites when the level
  // changes; see levelOf in logger.capnp. Without that page, a copy of the level as first answered,
  // which a later change does not reach. Without a Logger, a level keeping everything, since
  // write() then drops lines itself.
  const uint8_t *find() {
    std::lock_guard lock(mutex_);
    if (const auto *found = slot_.load(std::memory_order_relaxed)) {
      return found;
    }

    // Asking sends a message, and the RPC stack sending it, or this library's own sending, may log.
    // Such a line is kept, rather than asking again from inside a question.
    if (sending_ || finding_ || !reach()) {
      return &kEverything;
    }

    finding_ = true;
    executor_.spawn(levelOf(executor_, *client_, *this));
    executor_.run();
    finding_ = false;

    if (!published_) {
      published_ = &copied_;
    }

    slot_.store(published_, std::memory_order_release);
    return published_;
  }

  // The Logger answers for this program as the Loader named it, which is the tag it logs under.
  static base::Task levelOf(base::Executor &executor, rpc::Logger::Client &logger, Logging &self) {
    auto answered = co_await logger.levelOfRequest().send();
    if (answered.ok()) {
      auto results = answered.results();
      self.copied_ = static_cast<uint8_t>(results.getLevel());

      if (answered.handles.pages.valid()) {
        try {
          self.pages_ = base::Pageset(answered.handles.pages.release());
          auto size = self.pages_.size();
          if (results.getSlot() < size) {
            self.vmar_ = base::Vmar::reserve(kCurrentAddressSpace, size);
            auto *mapped = reinterpret_cast<const uint8_t *>(
                self.vmar_.map(self.pages_, size, MemoryPermissions::kRead, MemoryCache::kWriteBack,
                               0, self.vmar_.start()));
            self.published_ = mapped + results.getSlot();
          }
        } catch (const std::exception &) {
          // The copy then serves, and changes to the level do not reach this program.
        }
      }
    }

    executor.stop();
  }

  // Kept for a program with no Logger, or while asking where its level is: trace, so nothing is
  // dropped here.
  static constexpr uint8_t kEverything = static_cast<uint8_t>(base::LogLevel::kTrace);

  // Serialize callers from separate threads, including initialization and sync round trips.
  // Recursive calls from logging's own machinery still reach the sending_ guard.
  std::recursive_mutex mutex_;
  base::Executor executor_;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Logger::Client> client_;
  bool reached_ = false;
  bool sending_ = false;
  bool finding_ = false;

  // This program's level: null until asked, then where to read it. Only ever set once.
  std::atomic<const uint8_t *> slot_ = nullptr;

  // What find() points slot_ at: the published byte, or the copy of the first answer.
  const uint8_t *published_ = nullptr;
  uint8_t copied_ = kEverything;

  // The published page's handle and mapping, held for as long as the program runs.
  base::Pageset pages_;
  base::Vmar vmar_;
};

Logging &logging() {
  // Created on first use, so a program linking this library but never logging creates no port or
  // executor.
  static Logging instance;
  return instance;
}

void writeLine(base::LogLevel level, const char *tag, const char *message, size_t length) {
  logging().write(level, tag, message, length);
}

bool enabledLine(base::LogLevel level, const char *) { return logging().enabled(level); }

void syncLines() { logging().sync(); }

constexpr base::LogOperations kOperations = {writeLine, enabledLine, syncLines};

// Installed before the program's code runs, which is the point of linking this library. A static
// constructor provides that timing, and only stores one pointer.
struct Install {
  Install() noexcept { base::setLogOperations(&kOperations); }
};

const Install kInstalled;
} // namespace
} // namespace desktop::log
