/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Logging over a channel
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <journal.capnp.h>
#include <journal.rpc.h>
#include <logger.capnp.h>
#include <logger.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string.h>
#include <string>

// The part of logging that needs a channel.
//
// libbase is below the RPC stack, so this installs itself into the table in <base/log.h> from a
// static constructor, as files.cpp does for files.
//
// Unlike files, falling back is not a failure: a program that cannot reach the Logger still logs to
// the kernel's debug port. So anything below may give up, losing only the routing, and a program
// for which the port is right can say so with logToDebugPort.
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
    if (reached_) {
      return client_ != nullptr;
    }

    reached_ = true;

    auto bootstrap = base::bootstrapChannel();
    if (!bootstrap.isValid() || !executor_.valid()) {
      return false;
    }

    ChannelHandle service;
    executor_.spawn(open(executor_, bootstrap, service));
    executor_.run();

    if (!service.isValid()) {
      return false;
    }

    transport_ = std::make_unique<base::rpc::Client>(executor_, service, rpc::Logger::kInterfaceId);
    client_ = std::make_unique<rpc::Logger::Client>(*transport_);
    transport_->start();
    return true;
  }

  void write(base::LogLevel level, const char *tag, const char *message, size_t length) {
    if (sending_ || !reach()) {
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

    // One-way, so the result only says whether the message was written; if the channel is full,
    // this line is dropped. That is the trade $oneWay makes.
    request.send();

    sending_ = false;
  }

  // A round trip to the Logger first: it handles one caller's messages in order, so once it
  // answers, every line sent before has been written to the kernel's debug port, where the Journal
  // reads.
  void sync() {
    if (sending_ || !reach()) {
      return;
    }

    sending_ = true;
    executor_.spawn(syncing(executor_, *client_));
    executor_.run();
    sending_ = false;
  }

  bool enabled(base::LogLevel level, const char *tag) {
    // Only this program's own tag is answered locally. Lines under another tag are sent and
    // filtered at the Logger, since the level for a tag this program does not own cannot be cached
    // here. That costs a message for a line that may be dropped, which is rare.
    const auto *own = base::logTag();
    if (!tag || !own || strcmp(tag, own)) {
      return true;
    }

    // Asked once and cached, since this is on every line's path and a round trip per line would
    // cost more than sending it.
    //
    // The cost is that setLevel does not reach a program that already asked. Raising a driver's
    // level at run time would need the Logger to push changes rather than be asked; that event does
    // not exist yet.
    if (!known_) {
      if (!reach()) {
        return true;
      }

      known_ = true;
      threshold_ = base::LogLevel::kTrace;
      executor_.spawn(levelOf(executor_, *client_, own, threshold_));
      executor_.run();
    }

    return level >= threshold_;
  }

private:
  static base::Task open(base::Executor &executor, ChannelHandle bootstrap, ChannelHandle &found) {
    base::rpc::Client transport(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId);
    rpc::ServiceRegistry::Client registry(transport);
    transport.start();

    auto request = registry.openRequest();
    request.setName("logger");

    auto opened = co_await request.send();
    if (opened.ok()) {
      found = opened.handles.service;
    }

    transport.stop();
    executor.stop();
  }

  // Opens the Journal each time rather than keeping it: this is rare, and a program that never
  // syncs should not hold a channel to it.
  static base::Task syncing(base::Executor &executor, rpc::Logger::Client &logger) {
    auto written = logger.levelOfRequest();
    written.setTag("");
    co_await written.send();

    ChannelHandle journal;
    auto bootstrap = base::bootstrapChannel();
    if (bootstrap.isValid()) {
      base::rpc::Client transport(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId);
      rpc::ServiceRegistry::Client registry(transport);
      transport.start();

      auto request = registry.openRequest();
      request.setName("journal");
      auto opened = co_await request.send();
      if (opened.ok()) {
        journal = opened.handles.service;
      }

      transport.stop();
    }

    if (journal.isValid()) {
      base::Channel owned(journal);
      base::rpc::Client transport(executor, owned.handle(), rpc::Journal::kInterfaceId);
      rpc::Journal::Client client(transport);
      transport.start();
      co_await client.syncRequest().send();
      transport.stop();
    }

    executor.stop();
  }

  static base::Task levelOf(base::Executor &executor, rpc::Logger::Client &logger, std::string tag,
                            base::LogLevel &found) {
    auto request = logger.levelOfRequest();
    request.setTag(tag);

    auto answered = co_await request.send();
    if (answered.ok()) {
      found = static_cast<base::LogLevel>(static_cast<uint32_t>(answered.results().getLevel()));
    }

    executor.stop();
  }

  base::Executor executor_;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Logger::Client> client_;
  bool reached_ = false;
  bool sending_ = false;
  bool known_ = false;
  base::LogLevel threshold_ = base::LogLevel::kTrace;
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

bool enabledLine(base::LogLevel level, const char *tag) { return logging().enabled(level, tag); }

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
