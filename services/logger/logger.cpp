/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Logger
 *   Desktop Core Program
 **********************************************************/
#include "filter.h"
#include "keeper.h"

#include <algorithm>
#include <base/executor.h>
#include <base/log.h>
#include <base/memory.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/system/debug.h>
#include <base/system/trace.h>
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

// What the last boot kept, mapped the first time a caller asks for it. See debugPreviousLog.
class PreviousLog {
public:
  // Up to `capacity` bytes from `position`, empty at the end. False if there is no such log.
  bool read(uint64_t position, size_t capacity, std::string_view &text) {
    if (!asked_) {
      asked_ = true;
      map();
    }
    if (!text_) {
      return false;
    }

    text = (position < length_)
               ? std::string_view(text_ + position, std::min<size_t>(capacity, length_ - position))
               : std::string_view();
    return true;
  }

private:
  void map() {
    desktop::PagesetHandle pages;
    size_t length = 0;
    if (desktop::base::debugPreviousLog(desktop::base::systemHandle(), &pages, &length) !=
        desktop::SystemCallError::kSuccess) {
      return;
    }

    pages_ = desktop::base::Pageset(pages);
    auto extent = pages_.size();
    vmar_ = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
    text_ = reinterpret_cast<const char *>(
        vmar_.map(pages_, extent, desktop::MemoryPermissions::kRead,
                  desktop::MemoryCache::kWriteBack, 0, vmar_.start()));
    length_ = length;
  }

  bool asked_ = false;
  desktop::base::Pageset pages_;
  desktop::base::Vmar vmar_;
  const char *text_ = nullptr;
  size_t length_ = 0;
};

// What every caller shares: what is kept, where kept lines go, and the page levels are published
// in.
class Logs {
public:
  explicit Logs(desktop::logger::Keeper &keeper)
      : keeper_(keeper), published_(page_.slots(), page_.size()) {}

  desktop::logger::Filter &filter() { return filter_; }
  desktop::logger::Keeper &keeper() { return keeper_; }
  const PublishedPage &page() const { return page_; }
  desktop::logger::Published &published() { return published_; }
  PreviousLog &previous() { return previous_; }

private:
  desktop::logger::Filter filter_;
  PreviousLog previous_;
  desktop::logger::Keeper &keeper_;

  // Declared in this order so the page exists before the slots in it are described.
  PublishedPage page_;
  desktop::logger::Published published_;
};

// Who a caller is and what it may do, from what the Loader said when it connected, never from a
// message. See Provider.connect and library/loader.md#declared-use.
struct Caller {
  // The program, as the Loader names it: its installed name, or the path it was started from.
  // Empty for the Loader's own opens.
  std::string identity;

  // Whether this is one of the Loader's own opens, which alone may keep the log.
  bool loader = false;

  // Whether it may change levels (`logger:levels`) and read the kernel's log (`logger:read`).
  bool levels = false;
  bool read = false;
};

// The name a caller's identity gives it among tags: the last component of a path.
std::string_view baseName(std::string_view identity) {
  auto slash = identity.rfind('/');
  return (slash == std::string_view::npos) ? identity : identity.substr(slash + 1);
}

// The tag a caller's line is written under: its identity, which it cannot choose, followed by the
// tag it asked for in parentheses when that names something else, as a driver names its device.
// The Loader's own lines keep the tag they ask for.
std::string tagFor(const Caller &caller, std::string_view asked) {
  if (caller.identity.empty()) {
    return std::string(asked);
  }
  if (asked.empty() || (asked == caller.identity) || (asked == baseName(caller.identity))) {
    return caller.identity;
  }
  return caller.identity + " (" + std::string(asked) + ")";
}

// Writes a message as one line per line it holds, each under the tag, so a message cannot start a
// line that seems to be another program's. A carriage return, which could take a terminal showing
// the log back over the tag, is written as a space.
void writeLines(desktop::base::LogLevel level, std::string_view tag, std::string_view message) {
  std::string line;
  do {
    auto end = message.find('\n');
    line.assign(message.substr(0, end));
    std::replace(line.begin(), line.end(), '\r', ' ');
    writeToPort(level, tag, line);
    message = (end == std::string_view::npos) ? std::string_view() : message.substr(end + 1);
  } while (!message.empty());
}

// One caller's connection.
class LoggerImplementation : public desktop::rpc::Logger::Service {
public:
  LoggerImplementation(Logs &logs, Caller caller) : logs_(logs), caller_(std::move(caller)) {}

  desktop::base::rpc::Handled write(WriteContext context) override {
    auto parameters = context.params();
    auto tag = parameters.getTag();
    auto message = parameters.getMessage();
    auto level = toLogLevel(parameters.getLevel());

    // Filtered by the program, whatever it asked to be called: levels are a program's.
    std::string_view asked(tag.cStr(), tag.size());
    if (logs_.filter().keeps(level, caller_.identity.empty() ? asked : caller_.identity)) {
      writeLines(level, tagFor(caller_, asked), std::string_view(message.cStr(), message.size()));
    }

    // No reply: the method is $oneWay.
    co_return;
  }

  desktop::base::rpc::Handled setLevel(SetLevelContext context) override {
    if (!caller_.levels) {
      refuse(context, "change levels", "logger:levels");
      co_return;
    }

    auto tag = context.params().getTag();
    auto level = toLogLevel(context.params().getLevel());

    // An empty tag means the default, which cannot collide with any program's name.
    if (tag.size() == 0) {
      logs_.filter().setDefault(level);
    } else {
      logs_.filter().set(std::string_view(tag.cStr(), tag.size()), level);
    }

    logs_.published().update(logs_.filter());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled clearLevel(ClearLevelContext context) override {
    if (!caller_.levels) {
      refuse(context, "change levels", "logger:levels");
      co_return;
    }

    auto tag = context.params().getTag();
    if (!logs_.filter().clear(std::string_view(tag.cStr(), tag.size()))) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    logs_.published().update(logs_.filter());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled levels(LevelsContext context) override {
    const auto &filter = logs_.filter();
    auto results = context.results();
    results.setDefaultLevel(toSchemaLevel(filter.defaultLevel()));

    const auto &overrides = filter.overrides();
    auto rules = results.initRules(static_cast<unsigned>(overrides.size()));
    for (size_t at = 0; at < overrides.size(); ++at) {
      rules[static_cast<unsigned>(at)].setTag(overrides[at].tag);
      rules[static_cast<unsigned>(at)].setLevel(toSchemaLevel(overrides[at].level));
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled levelOf(LevelOfContext context) override {
    const auto &name = caller_.identity;
    auto results = context.results();
    results.setLevel(toSchemaLevel(logs_.filter().levelFor(name)));

    // The Loader's own opens have no program to find a slot for, and are left with slot 0.
    if (logs_.page().slots() && !name.empty()) {
      try {
        context.handles.pages = logs_.page().share();
        results.setSlot(logs_.published().slotFor(name, logs_.filter()));
      } catch (const std::exception &thrown) {
        desktop::base::log(desktop::base::LogLevel::kWarning,
                           "Levels cannot be shared with %s: %s.", name.c_str(), thrown.what());
      }
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled keep(KeepContext context) override {
    // Kept at a path the caller names, written by a program that can write anywhere.
    if (!caller_.loader) {
      refuse(context, "keep the log", nullptr);
      co_return;
    }

    auto path = context.params().getPath();
    auto error = co_await logs_.keeper().keep(std::string(path.cStr(), path.size()));
    context.results().setError(error);
    context.reply();
  }

  desktop::base::rpc::Handled sync(SyncContext context) override {
    if (logs_.keeper().keeping()) {
      co_await logs_.keeper().sync();
    }

    context.reply();
  }

  desktop::base::rpc::Handled read(ReadContext context) override {
    // Every program's lines are in it.
    if (!caller_.read) {
      refuse(context, "read the log", "logger:read");
      co_return;
    }

    if (context.params().getPrevious()) {
      auto position = context.params().getPosition();
      std::string_view text;
      if (!logs_.previous().read(position, kReadChunk, text)) {
        context.fail(desktop::SystemCallError::kNotFound);
        co_return;
      }

      context.results().setStart(position);
      auto data = context.results().initData(static_cast<unsigned>(text.size()));
      if (!text.empty()) {
        std::memcpy(data.begin(), text.data(), text.size());
      }
      context.reply();
      co_return;
    }

    char buffer[kReadChunk];
    uint64_t start = 0;
    size_t copied = sizeof(buffer);
    auto error = desktop::base::debugLogRead(
        desktop::base::systemHandle(), context.params().getPosition(), buffer, &copied, &start);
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

  desktop::base::rpc::Handled readTrace(ReadTraceContext context) override {
    if (!caller_.read) {
      refuse(context, "read the kernel's trace", "logger:read");
      co_return;
    }

    // Under the 64 KB a reply may carry, with room for its header.
    constexpr size_t kTraceChunk = 48 * 1024;
    std::vector<char> buffer(kTraceChunk);
    auto copied = buffer.size();
    auto error = desktop::base::traceReadKernel(
        desktop::base::systemHandle(), context.params().getFirst(), buffer.data(), &copied);
    if (error != desktop::SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }

    auto data = context.results().initData(static_cast<unsigned>(copied));
    if (copied) {
      std::memcpy(data.begin(), buffer.data(), copied);
    }
    context.reply();
    co_return;
  }

private:
  // Fails a call the caller may not make with kAccessDenied, saying what it lacks.
  template <typename Context> void refuse(Context &context, const char *what, const char *scope) {
    if (scope) {
      desktop::base::logWarning("%s may not %s: it was not given %s.", caller_.identity.c_str(),
                                what, scope);
    } else {
      desktop::base::logWarning("%s may not %s: only the Loader may.", caller_.identity.c_str(),
                                what);
    }
    context.fail(desktop::SystemCallError::kAccessDenied);
  }

  Logs &logs_;
  Caller caller_;
};

// This program's own lines, filtered and written like everything else it receives rather than
// through the fallback, which has its own threshold.
Logs *Self = nullptr;

void writeOwnLine(desktop::base::LogLevel level, const char *tag, const char *message,
                  size_t length) {
  desktop::base::logToPort(level, tag, message, length);
}

bool keepsOwnLine(desktop::base::LogLevel level, const char *tag) {
  return !Self || Self->filter().keeps(level, tag ? tag : "");
}

constexpr desktop::base::LogOperations kOwnOperations = {writeOwnLine, keepsOwnLine, nullptr};

// Each connect carries one caller's channel, with who the caller is.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, Logs &logs)
      : executor_(executor), logs_(logs) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    // Callers that have gone, swept here since a connection is the next thing to happen in a
    // service driven by its callers. Each takes its channel with it. A finished server can still
    // have calls in flight (keep and sync wait on the keeper), so it waits for those too.
    std::erase_if(callers_, [](const auto &caller) {
      return caller.server->finished() && caller.server->idle();
    });

    auto parameters = context.params();
    Caller caller;
    caller.identity = parameters.getApplication().cStr();
    caller.loader = (parameters.getSession() == 0);
    for (auto scope : parameters.getScopes()) {
      caller.levels = caller.levels || (scope == "levels");
      caller.read = caller.read || (scope == "read");
    }

    // Kept, since the server reads the channel from a coroutine that outlives this call.
    Connection connection;
    connection.service = std::make_unique<LoggerImplementation>(logs_, std::move(caller));
    connection.server = std::make_unique<desktop::rpc::Logger::Server>(
        executor_, context.paramHandles.client.take(), *connection.service);
    connection.server->start();
    callers_.push_back(std::move(connection));

    context.reply();
    co_return;
  }

private:
  // Destroyed server first, since it calls into its service.
  struct Connection {
    std::unique_ptr<LoggerImplementation> service;
    std::unique_ptr<desktop::rpc::Logger::Server> server;
  };

  desktop::base::Executor &executor_;
  Logs &logs_;
  std::vector<Connection> callers_;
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
  desktop::logger::Keeper keeper(executor);
  Logs service(keeper);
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

  executor.run();
  return 0;
}
