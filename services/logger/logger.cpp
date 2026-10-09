/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Logger
 *   Desktop Core Program
 **********************************************************/
#include "filter.h"
#include "keeper.h"

#include <base/executor.h>
#include <base/log.h>
#include <base/memory.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/system/debug.h>
#include <base/vmar.h>
#include <cstring>
#include <desktop/boot_archive.h>
#include <exception>
#include <logger.capnp.h>
#include <logger.rpc.h>
#include <memory>
#include <service_registry.rpc.h>
#include <settings/archived.h>
#include <stdlib.h>
#include <string>
#include <string_view>
#include <vector>

// Receives every program's log lines.
//
// A small, ordinary service that decides two things: how much of what it receives is kept, and
// where kept lines go. Levels, tags and formatting are handled in the caller, since the arguments
// belong to the caller, and a format string with pointers sent over a channel would mean nothing
// here.
//
// Nothing in this program may use printf. Its own output is logged through the same libbase
// fallback its callers use before they can reach it, which writes to this program's own target, the
// debug port. Printing would write to the terminal, which is a program that logs.
namespace {

constexpr std::string_view kConfiguration = desktop::settings::archived::kLogDomain;
constexpr size_t kReadChunk = 16 * 1024;

// One page of published levels: a slot per tag, far more tags than a system has.
constexpr size_t kPublishedSize = 4096;

// Logger output target: the kernel debug port. The kernel keeps a copy of what reaches it, which
// the Keeper stores on a boot that asks; see services/output.md.
void writeToPort(desktop::base::LogLevel level, std::string_view tag, std::string_view message) {
  // logToPort rather than logTagged, which would apply a second filter with the wrong thresholds:
  // the filter above has already decided to keep this line.
  desktop::base::logToPort(level, std::string(tag).c_str(), message.data(), message.size());
}

desktop::base::LogLevel toLogLevel(::Level level) {
  // The two enumerations are in the same order by design, and the cast relies on it. An
  // out-of-range value comes from a caller built against a different schema, and info neither hides
  // it nor floods the log.
  auto value = static_cast<uint32_t>(level);
  return (value <= static_cast<uint32_t>(desktop::base::LogLevel::kFatal))
             ? static_cast<desktop::base::LogLevel>(value)
             : desktop::base::LogLevel::kInfo;
}

::Level toSchemaLevel(desktop::base::LogLevel level) {
  return static_cast<::Level>(static_cast<uint32_t>(level));
}

// The page levelOf hands out, mapped writable here. See Published in filter.h.
class PublishedPage {
public:
  PublishedPage() {
    try {
      // Allocated here, since clients may not allocate pages and the slots must exist before a
      // client reads them.
      pages_ = desktop::base::Pageset::create(kPublishedSize);
      pages_.alloc(0, kPublishedSize);
      vmar_ = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kPublishedSize);
      slots_ = reinterpret_cast<uint8_t *>(
          vmar_.map(pages_, kPublishedSize, desktop::MemoryPermissions::kReadWrite,
                    desktop::MemoryCache::kWriteBack, 0, vmar_.start()));
    } catch (const std::exception &thrown) {
      // Programs then keep the level they were first told, as levelOf's answer still says it.
      desktop::base::log(desktop::base::LogLevel::kWarning,
                         "Levels cannot be published, so changes reach only this program: %s.",
                         thrown.what());
      slots_ = nullptr;
    }
  }

  uint8_t *slots() const { return slots_; }
  size_t size() const { return slots_ ? kPublishedSize : 0; }

  // A handle a client can map and read but not change.
  desktop::base::Pageset share() const {
    return pages_.duplicate(desktop::PagesetRights::kTransfer | desktop::PagesetRights::kRead |
                            desktop::PagesetRights::kObserve);
  }

private:
  desktop::base::Pageset pages_;
  desktop::base::Vmar vmar_;
  uint8_t *slots_ = nullptr;
};

class LoggerImplementation : public desktop::rpc::Logger::Service {
public:
  explicit LoggerImplementation(desktop::logger::Keeper &keeper)
      : keeper_(keeper), published_(page_.slots(), page_.size()) {}

  desktop::base::rpc::Handled write(WriteContext context) override {
    auto parameters = context.params();
    auto tag = parameters.getTag();
    auto message = parameters.getMessage();
    auto level = toLogLevel(parameters.getLevel());

    std::string_view name(tag.cStr(), tag.size());

    if (filter_.keeps(level, name)) {
      writeToPort(level, name, std::string_view(message.cStr(), message.size()));
    }

    // No reply: the method is $oneWay.
    co_return;
  }

  desktop::base::rpc::Handled setLevel(SetLevelContext context) override {
    auto tag = context.params().getTag();
    auto level = toLogLevel(context.params().getLevel());

    // An empty tag means the default, which cannot collide with any program's name.
    if (tag.size() == 0) {
      filter_.setDefault(level);
    } else {
      filter_.set(std::string_view(tag.cStr(), tag.size()), level);
    }

    published_.update(filter_);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled clearLevel(ClearLevelContext context) override {
    auto tag = context.params().getTag();
    if (!filter_.clear(std::string_view(tag.cStr(), tag.size()))) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    published_.update(filter_);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled levels(LevelsContext context) override {
    auto results = context.results();
    results.setDefaultLevel(toSchemaLevel(filter_.defaultLevel()));

    const auto &overrides = filter_.overrides();
    auto rules = results.initRules(static_cast<unsigned>(overrides.size()));
    for (size_t at = 0; at < overrides.size(); ++at) {
      rules[static_cast<unsigned>(at)].setTag(overrides[at].tag);
      rules[static_cast<unsigned>(at)].setLevel(toSchemaLevel(overrides[at].level));
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled levelOf(LevelOfContext context) override {
    auto tag = context.params().getTag();
    std::string_view name(tag.cStr(), tag.size());
    auto results = context.results();
    results.setLevel(toSchemaLevel(filter_.levelFor(name)));

    if (page_.slots()) {
      try {
        context.handles.pages = page_.share();
        results.setSlot(published_.slotFor(name, filter_));
        results.setSize(page_.size());
      } catch (const std::exception &thrown) {
        desktop::base::log(desktop::base::LogLevel::kWarning,
                           "Levels cannot be shared with %s: %s.", std::string(name).c_str(),
                           thrown.what());
      }
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled keep(KeepContext context) override {
    auto path = context.params().getPath();
    co_await keeper_.keep(std::string(path.cStr(), path.size()));
    context.reply();
  }

  desktop::base::rpc::Handled sync(SyncContext context) override {
    if (keeper_.keeping()) {
      co_await keeper_.sync();
    }

    context.reply();
  }

  desktop::base::rpc::Handled read(ReadContext context) override {
    char buffer[kReadChunk];
    uint64_t start = 0;
    size_t copied = 0;
    auto error =
        desktop::base::debugLogRead(desktop::base::systemHandle(), context.params().getPosition(),
                                    buffer, sizeof(buffer), &start, &copied);
    if (error != desktop::SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    context.results().setStart(start);
    auto data = context.results().initData(static_cast<unsigned>(copied));
    if (copied) {
      std::memcpy(data.begin(), buffer, copied);
    }
    context.reply();
    co_return;
  }

  desktop::logger::Filter &filter() { return filter_; }

private:
  desktop::logger::Filter filter_;
  desktop::logger::Keeper &keeper_;

  // Declared in this order so the page exists before the slots in it are described.
  PublishedPage page_;
  desktop::logger::Published published_;
};

// This program's own lines, filtered and written like everything else it receives rather than
// through the fallback, which has its own threshold.
LoggerImplementation *Self = nullptr;

void writeOwnLine(desktop::base::LogLevel level, const char *tag, const char *message,
                  size_t length) {
  desktop::base::logToPort(level, tag, message, length);
}

bool keepsOwnLine(desktop::base::LogLevel level, const char *tag) {
  return !Self || Self->filter().keeps(level, tag ? tag : "");
}

constexpr desktop::base::LogOperations kOwnOperations = {writeOwnLine, keepsOwnLine, nullptr};

// Each connect carries one caller's channel. The channel identifies the caller, which would allow
// per-caller levels later.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, LoggerImplementation &service)
      : executor_(executor), service_(service) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    // Callers that have gone, swept here since a connection is the next thing to happen in a
    // service driven by its callers. Each takes its channel with it. A finished server can still
    // have calls in flight (keep and sync wait on the keeper), so it waits for those too.
    std::erase_if(callers_,
                  [](const auto &caller) { return caller->finished() && caller->idle(); });

    // Kept, since the server reads the channel from a coroutine that outlives this call.
    auto server = std::make_unique<desktop::rpc::Logger::Server>(
        executor_, context.paramHandles.client.take(), service_);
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

// The system.log settings, from the boot archive's copy of the schema rather than the namespace.
//
// It must be the archive: reaching the namespace means opening "vfs", which starts the Vfs service,
// which logs, so the Logger would wait on a program waiting on it. The archive is mapped before any
// program runs and costs no messages.
void readConfiguration(desktop::logger::Filter &filter) {
  desktop::PagesetHandle pages;
  if (desktop::base::pagesetBootArchive(&pages) != desktop::SystemCallError::kSuccess) {
    return;
  }

  auto pageset = desktop::base::Pageset(pages);
  desktop::ObjectInfo described;
  if (desktop::base::objectInfo(pages, &described) != desktop::SystemCallError::kSuccess) {
    return;
  }
  auto extent = static_cast<size_t>(described.pageset.size);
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
    // No file is normal; it means the defaults, which a working boot uses.
    return;
  }

  std::string error;
  if (!desktop::logger::readConfiguration(
          std::string_view(static_cast<const char *>(file.data), file.size), filter, error)) {
    desktop::base::log(desktop::base::LogLevel::kError, "%.*s is not a log schema: %s.",
                       static_cast<int>(kConfiguration.size()), kConfiguration.data(),
                       error.c_str());
  }
}
} // namespace

int main(int, char *argv[], char *[]) {
  // Before logging anything. libbase-cpp installed the Logger client here as in every program, but
  // for this program that would mean sending messages to itself. This routes to the same port
  // directly.
  desktop::base::logToDebugPort();

  // The channel to serve on. A program without one was launched directly rather than declared, and
  // has no callers.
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

  // Idle, with no thread, unless the Loader asks it to keep the log.
  desktop::logger::Keeper keeper(executor.port());
  LoggerImplementation service(keeper);
  Self = &service;
  desktop::base::setLogOperations(&kOwnOperations);

  try {
    readConfiguration(service.filter());
  } catch (const std::exception &thrown) {
    desktop::base::log(desktop::base::LogLevel::kError, "Reading the configuration failed: %s.",
                       thrown.what());
  }

  // The per-boot request, applied over the install's settings. The Loader puts the command line's
  // `log=` in every process's environment.
  std::vector<std::string> ignored;
  desktop::logger::applySpecification(getenv("DESKTOP_LOG"), service.filter(), ignored);
  for (const auto &item : ignored) {
    desktop::base::log(desktop::base::LogLevel::kWarning, "\"%s\" names no level; ignored.",
                       item.c_str());
  }

  desktop::base::log(desktop::base::LogLevel::kInfo, "Keeping %s and above.",
                     desktop::base::logLevelName(service.filter().defaultLevel()));

  ProviderImplementation provided(executor, service);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
  server.start();

  // The only packets not belonging to a binding are the keeper's answers.
  executor.run(desktop::logger::Keeper::resume);
  return 0;
}
