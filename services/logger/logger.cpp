/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Logger
 *   Desktop Core Program
 **********************************************************/
#include "filter.h"

#include <base/executor.h>
#include <base/log.h>
#include <base/memory.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/system/debug.h>
#include <base/vmar.h>
#include <desktop/boot_archive.h>
#include <exception>
#include <logger.capnp.h>
#include <logger.rpc.h>
#include <memory>
#include <service_registry.rpc.h>
#include <stdlib.h>
#include <string>
#include <string_view>
#include <vector>

// Where everything the system says about itself arrives.
//
// It is a service like any other and it is deliberately small. What it decides is two things: how
// much of what it is told is kept, and where the kept part goes. Everything else -- the levels, the
// tag, the formatting -- happened in the caller, because the arguments were the caller's and a
// message that crossed a channel as a format string and a list of pointers would be a message whose
// pointers mean nothing here.
//
// **Nothing in this program may use printf.** It is a service, so what it has to say is a log line
// like any other, and it says it through the same libbase fallback its callers use before they can
// reach it -- which lands on the port that is this program's own target. A Logger that printed
// would be a Logger writing to the console, which is a program, which logs.
namespace {

constexpr std::string_view kConfiguration = "/Desktop/Configuration/Log.json";

// One target: the kernel's debug port, reached the way anything below the RPC stack reaches it.
//
// A second one that writes a file is what the target list is shaped for and is not here, because
// writing a file needs writing to work -- phase 9 of services/files.md. When it arrives this is
// where it goes, and the interface above does not change.
void writeToPort(desktop::base::LogLevel level, std::string_view tag, std::string_view message) {
  // logToPort and not logTagged, which would be a second filter on terms that are not this
  // program's: by the time a line reaches here the filter above has already decided to keep it.
  // Going back through the fallback is exactly how this dropped every debug line it had kept.
  desktop::base::logToPort(level, std::string(tag).c_str(), message.data(), message.size());
}

desktop::base::LogLevel toLogLevel(::Level level) {
  // The two enumerations are written in the same order deliberately, and the cast is what says so.
  // A value outside the range is a caller built against something else, and info is the answer that
  // neither hides it nor floods the log with it.
  auto value = static_cast<uint32_t>(level);
  return (value <= static_cast<uint32_t>(desktop::base::LogLevel::kFatal))
             ? static_cast<desktop::base::LogLevel>(value)
             : desktop::base::LogLevel::kInfo;
}

::Level toSchemaLevel(desktop::base::LogLevel level) {
  return static_cast<::Level>(static_cast<uint32_t>(level));
}

class LoggerImplementation : public desktop::rpc::Logger::Service {
public:
  desktop::base::rpc::Handled write(WriteContext context) override {
    auto parameters = context.params();
    auto tag = parameters.getTag();
    auto message = parameters.getMessage();
    auto level = toLogLevel(parameters.getLevel());

    std::string_view name(tag.cStr(), tag.size());

    if (filter_.keeps(level, name)) {
      writeToPort(level, name, std::string_view(message.cStr(), message.size()));
    }

    // No reply. It is $oneWay, and the context has nothing to send one with.
    co_return;
  }

  desktop::base::rpc::Handled setLevel(SetLevelContext context) override {
    auto tag = context.params().getTag();
    auto level = toLogLevel(context.params().getLevel());

    // An empty tag is the default rather than a tag whose name is nothing, which is the one
    // spelling that cannot collide with a program's name.
    if (tag.size() == 0) {
      filter_.setDefault(level);
    } else {
      filter_.set(std::string_view(tag.cStr(), tag.size()), level);
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled levelOf(LevelOfContext context) override {
    auto tag = context.params().getTag();
    context.results().setLevel(
        toSchemaLevel(filter_.levelFor(std::string_view(tag.cStr(), tag.size()))));
    context.reply();
    co_return;
  }

  desktop::logger::Filter &filter() { return filter_; }

private:
  desktop::logger::Filter filter_;
};

// This program's own lines, which go through its own filter and its own target rather than through
// the fallback. A Logger is a service, so what it says about itself is a log line like any other
// and should be kept on the same terms as everything else it is told -- which the fallback, with a
// threshold of its own, would not do.
LoggerImplementation *Self = nullptr;

void writeOwnLine(desktop::base::LogLevel level, const char *tag, const char *message,
                  size_t length) {
  desktop::base::logToPort(level, tag, message, length);
}

bool keepsOwnLine(desktop::base::LogLevel level, const char *tag) {
  return !Self || Self->filter().keeps(level, tag ? tag : "");
}

constexpr desktop::base::LogOperations kOwnOperations = {writeOwnLine, keepsOwnLine};

// Each connect carries one caller's channel and nothing else. The channel is the identity, which is
// also what makes a per-caller level meaningful later: this knows which channel a line came in on.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, LoggerImplementation &service)
      : executor_(executor), service_(service) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto channel = context.paramHandles.client;

    // Kept, because the server reads the channel from a coroutine that outlives this call. Nothing
    // collects them: this process ends when the machine has no further use for it.
    auto server = std::make_unique<desktop::rpc::Logger::Server>(executor_, channel, service_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  LoggerImplementation &service_;
  std::vector<std::unique_ptr<desktop::rpc::Logger::Server>> callers_;
};

// The configuration, out of the boot archive rather than out of the namespace.
//
// It has to be the archive. Reaching the namespace means opening "vfs", which starts the Vfs
// service, which logs -- so a Logger that read its configuration through the file system would be
// waiting on a program that is waiting on it. The archive is already mapped by the time any program
// runs and costs no message at all.
void readConfiguration(desktop::logger::Filter &filter) {
  size_t extent = 0;
  desktop::PagesetHandle pages;

  if (desktop::base::pagesetBootArchive(&pages, &extent) != desktop::SystemCallError::kSuccess) {
    return;
  }

  auto pageset = desktop::base::Pageset(desktop::base::PagesetRef(pages, extent));
  auto vmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
  auto base =
      reinterpret_cast<const void *>(vmar.map(pageset, extent, desktop::MemoryPermissions::kRead,
                                              desktop::MemoryCache::kWriteBack, 0, vmar.start()));

  desktop::BootArchive reader(base, extent);
  if (!reader) {
    return;
  }

  desktop::BootArchive::File file;
  if (!reader.find(kConfiguration, file)) {
    // No file is not a mistake. It means the defaults, which are what a working boot looks like.
    return;
  }

  std::string error;
  if (!desktop::logger::readConfiguration(
          std::string_view(static_cast<const char *>(file.data), file.size), filter, error)) {
    desktop::base::log(desktop::base::LogLevel::kError, "%.*s is not a configuration: %s.",
                       static_cast<int>(kConfiguration.size()), kConfiguration.data(),
                       error.c_str());
  }
}
} // namespace

int main(int, char *argv[], char *[]) {
  // Before anything else says anything. libbase-cpp installed the Logger client in this program as
  // it does in every other, and this is the one program for which that is the wrong answer: its own
  // lines would be a message to itself. What it installs below is the same port by another route.
  desktop::base::logToDebugPort();

  // The channel this was started to answer on. A program that finds nothing here was launched
  // rather than declared, and has nobody to serve.
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::log(desktop::base::LogLevel::kError,
                       "%s was not started as a service and has nothing to answer.", argv[0]);
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::log(desktop::base::LogLevel::kError, "%s has no port to run on.", argv[0]);
    return 1;
  }

  LoggerImplementation service;
  Self = &service;
  desktop::base::setLogOperations(&kOwnOperations);

  try {
    readConfiguration(service.filter());
  } catch (const std::exception &thrown) {
    desktop::base::log(desktop::base::LogLevel::kError, "Reading the configuration failed: %s.",
                       thrown.what());
  }

  // And what this run asked for, over what the install keeps. The Loader puts the command line's
  // `log=` in every process's environment, so this is where a person's request for one boot lands.
  std::vector<std::string> ignored;
  desktop::logger::applySpecification(getenv("DESKTOP_LOG"), service.filter(), ignored);
  for (const auto &item : ignored) {
    desktop::base::log(desktop::base::LogLevel::kWarning, "\"%s\" names no level; ignored.",
                       item.c_str());
  }

  desktop::base::log(desktop::base::LogLevel::kInfo, "Keeping %s and above.",
                     desktop::base::logLevelName(service.filter().defaultLevel()));

  ProviderImplementation provided(executor, service);
  desktop::rpc::Provider::Server server(executor, provider, provided);
  server.start();
  executor.run();
  return 0;
}
