/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Logging over a channel
 *   Desktop Log Library
 **********************************************************/
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <logger.capnp.h>
#include <logger.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string.h>
#include <string>

// The half of logging that needs a channel.
//
// libbase is below the RPC stack, so what connects the two is the table in <base/log.h>: this
// installs itself into it from a static constructor, and a program that does not link this library
// leaves it empty and reaches the kernel's debug port instead. It is the arrangement
// library/base-files already uses for files, for the same reason.
//
// What differs is that the fallback here is not a failure. A program with no log library still
// logs; it logs somewhere else. So everything below may give up at any point and the caller loses
// nothing but the routing.
namespace desktop::log {
namespace {

::Level schemaLevel(base::LogLevel level) {
  // The two enumerations are written in the same order deliberately, and the cast is what says so.
  return static_cast<::Level>(static_cast<uint32_t>(level));
}

// Everything this process holds on behalf of its logging.
//
// One executor of its own rather than the program's, and on a port of its own. A log call is made
// from wherever the program happens to be -- including from inside a service's own request handler
// -- so the message it sends has to be written there and then; running a loop of this library's own
// is what that means, and a separate port is what stops a program running an executor of its own
// having work taken off it.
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

    // A log call reached from inside this library's own machinery would be one that sends a message
    // in order to send a message. Nothing here logs today, but the RPC stack below it may come to,
    // and the recursion that would cause is not something a caller could diagnose.
    sending_ = true;

    auto request = client_->writeRequest();
    request.setLevel(schemaLevel(level));
    request.setTag(tag ? tag : "?");
    request.setMessage(capnp::Text::Reader(message, length));

    // One way, so this is the whole of it: what comes back says whether the message was written,
    // and a full channel means this line is gone. That is the trade $oneWay exists to make.
    request.send();

    sending_ = false;
  }

  bool enabled(base::LogLevel level, const char *tag) {
    // Only this program's own tag is answered from here. A line under somebody else's is sent and
    // filtered at the far end, because the level in force for a tag this program does not own is
    // not something one cached answer can stand for -- which is a message spent on a line that may
    // be dropped, and is the rare case by a long way.
    const auto *own = base::logTag();
    if (!tag || !own || strcmp(tag, own)) {
      return true;
    }

    // Asked once and kept, because this is on the path of every line and a round trip to find out
    // whether to send a line would cost more than sending it.
    //
    // What it costs is that setLevel does not reach a program that has already asked. Turning a
    // driver up at run time is a thing to be able to do and the level it is turned up from is read
    // at startup; making this live needs the Logger to push rather than be asked, which is an event
    // and is not built.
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
  // Built on first use rather than at startup, so that a program linking this library but never
  // saying anything makes no port and no executor.
  static Logging instance;
  return instance;
}

void writeLine(base::LogLevel level, const char *tag, const char *message, size_t length) {
  logging().write(level, tag, message, length);
}

bool enabledLine(base::LogLevel level, const char *tag) { return logging().enabled(level, tag); }

constexpr base::LogOperations kOperations = {writeLine, enabledLine};

// Installed before the program's own code runs, which is what linking this library means. A static
// constructor is the only place with that timing, and all it does is write one pointer.
struct Install {
  Install() noexcept { base::setLogOperations(&kOperations); }
};

const Install kInstalled;
} // namespace
} // namespace desktop::log
