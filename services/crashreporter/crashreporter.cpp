/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Crash reporter
 *   Desktop Crash Reporter
 **********************************************************/
#include "capture.h"
#include "minidump.h"
#include "record.h"
#include "symbols.h"
#include <algorithm>
#include <base/exception.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <cerrno>
#include <cinttypes>
#include <crashreporter.rpc.h>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <service_registry.rpc.h>
#include <string>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vector>

// Receives each crash the Loader is offered and nothing else handled; see
// services/crashreporter.md.
namespace desktop::crashreporter {
namespace {

// How many crashes `recent` lists, without their memory.
constexpr size_t kKeptCrashes = 32;

// How many crashes' files are kept in kDirectory, the newest.
constexpr size_t kKeptFiles = 16;

// How many objects' symbol tables are kept between crashes.
constexpr size_t kKeptSymbolTables = 16;

// How many frames the log gives the thread that raised the exception, and each of the others. The
// text report has every frame.
constexpr size_t kLoggedFramesOfRaiser = 64;
constexpr size_t kLoggedFramesOfOthers = 16;

// The service's own data directory (library/loader.md#opened-programs names it for every program).
constexpr const char *kDirectory = "/User/State/CrashReporter";

std::string hex(uint64_t value) {
  char text[24];
  snprintf(text, sizeof(text), "0x%" PRIx64, value);
  return text;
}

std::string hexBytes(const std::vector<uint8_t> &bytes) {
  std::string text;
  for (auto byte : bytes) {
    char pair[3];
    snprintf(pair, sizeof(pair), "%02x", byte);
    text += pair;
  }
  return text;
}

// Writes `contents` to `path` whole, through a temporary name, so a reader never sees half of it.
bool writeFile(const std::string &path, const void *contents, size_t size) {
  auto temporary = path + ".partial";
  auto descriptor = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (descriptor < 0) {
    return false;
  }
  const auto *from = static_cast<const uint8_t *>(contents);
  auto left = size;
  while (left) {
    auto written = write(descriptor, from, left);
    if (written <= 0) {
      close(descriptor);
      unlink(temporary.c_str());
      return false;
    }
    from += written;
    left -= static_cast<size_t>(written);
  }
  if ((close(descriptor) != 0) || (rename(temporary.c_str(), path.c_str()) != 0)) {
    unlink(temporary.c_str());
    return false;
  }
  return true;
}

// Removes the files of all but the newest kKeptFiles crashes. Their names start with when the crash
// happened, so the newest sort last.
void pruneFiles() {
  auto *directory = opendir(kDirectory);
  if (!directory) {
    return;
  }
  std::vector<std::string> stems;
  while (auto *entry = readdir(directory)) {
    std::string name = entry->d_name;
    auto dot = name.rfind('.');
    if ((name[0] == '.') || (dot == std::string::npos)) {
      continue;
    }
    stems.push_back(name.substr(0, dot));
  }
  closedir(directory);

  std::sort(stems.begin(), stems.end());
  stems.erase(std::unique(stems.begin(), stems.end()), stems.end());
  if (stems.size() <= kKeptFiles) {
    return;
  }
  for (size_t index = 0; index < stems.size() - kKeptFiles; ++index) {
    for (const auto *extension : {".txt", ".dmp"}) {
      unlink((std::string(kDirectory) + "/" + stems[index] + extension).c_str());
    }
  }
}

// The text report: the log's lines with every frame, then the objects that were loaded.
std::string textReport(const Crash &crash) {
  std::string text;
  for (const auto &line : describe(crash, SIZE_MAX, SIZE_MAX)) {
    text += line + "\n";
  }
  text += "\nObjects:\n";
  for (const auto &module : crash.modules) {
    text += "  " + hex(module.start) + "-" + hex(module.start + module.size) + " " + module.name +
            " " + module.path;
    if (!module.buildId.empty()) {
      text += " " + hexBytes(module.buildId);
    }
    text += "\n";
  }
  return text;
}

class Reporter {
public:
  explicit Reporter(base::Executor &executor) : executor_(executor) {}

  // Takes a crash the Loader gave; see CrashReporter.crashed.
  void take(base::Exception exception, base::Process process, const ExceptionReport &report,
            std::string program, std::string path, uint64_t session, bool service) {
    auto crash = std::make_unique<Crash>();
    crash->identifier = ++lastIdentifier_;
    crash->program = std::move(program);
    crash->path = std::move(path);
    crash->session = session;
    crash->service = service;
    crash->report = report;

    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    crash->time = now.tv_sec;

    executor_.spawn(handle(std::move(crash), std::move(exception), std::move(process)));
  }

  const std::deque<Crash> &recent() const { return recent_; }

private:
  // The order matters: everything that needs the process is read before anything that may wait,
  // and a service, which other programs may be waiting on, is ended before anything that waits for
  // a file. See services/crashreporter.md#what-happens.
  base::Task handle(std::unique_ptr<Crash> crash, base::Exception exception,
                    base::Process process) {
    capture(process.handle(), *crash);
    if (crash->service) {
      end(*crash, exception);
    }

    name(*crash, symbols_);
    for (const auto &line : describe(*crash, kLoggedFramesOfRaiser, kLoggedFramesOfOthers)) {
      base::logWarning("%s", line.c_str());
    }
    save(*crash);

    if (!crash->service) {
      end(*crash, exception);
    }

    crash->memory.clear();
    crash->memory.shrink_to_fit();
    recent_.push_back(std::move(*crash));
    if (recent_.size() > kKeptCrashes) {
      recent_.pop_front();
    }
    co_return;
  }

  // Ends the process by deciding its exception.
  void end(const Crash &crash, base::Exception &exception) {
    if (exception.valid() &&
        (base::exceptionResolve(exception.handle(), ExceptionResolution::kTerminate) !=
         SystemCallError::kSuccess)) {
      base::logWarning("Ending %s (process %" PRIu64 ") failed.", crash.program.c_str(),
                       crash.report.processId);
    }
    exception = {};
  }

  // Writes the crash's text report and minidump into kDirectory and records where.
  void save(Crash &crash) {
    if ((mkdir("/User/State", 0755) != 0) && (errno != EEXIST)) {
      warnUnsaved(crash);
      return;
    }
    if ((mkdir(kDirectory, 0755) != 0) && (errno != EEXIST)) {
      warnUnsaved(crash);
      return;
    }

    auto stem = std::string(kDirectory) + "/" + fileStem(crash);
    auto text = textReport(crash);
    if (writeFile(stem + ".txt", text.data(), text.size())) {
      crash.text = stem + ".txt";
    } else {
      warnUnsaved(crash);
    }
    auto dump = minidump(crash);
    if (writeFile(stem + ".dmp", dump.data(), dump.size())) {
      crash.dump = stem + ".dmp";
    } else {
      warnUnsaved(crash);
    }
    pruneFiles();
  }

  // Once, since a machine without a user volume says the same for every crash.
  void warnUnsaved(const Crash &crash) {
    if (!warnedUnsaved_) {
      warnedUnsaved_ = true;
      base::logWarning("The report of %s's crash could not be written in %s: %s.",
                       crash.program.c_str(), kDirectory, strerror(errno));
    }
  }

  base::Executor &executor_;
  SymbolCache symbols_{kKeptSymbolTables};
  std::deque<Crash> recent_;
  uint64_t lastIdentifier_ = 0;
  bool warnedUnsaved_ = false;
};

// One connection: the Loader's, which gives crashes, or a program's, which lists them.
class Connection : public rpc::CrashReporter::Service {
public:
  Connection(Reporter &service, bool fromLoader) : service_(service), fromLoader_(fromLoader) {}

  base::rpc::Handled crashed(CrashedContext context) override {
    if (!fromLoader_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    auto parameters = context.params();
    auto data = parameters.getReport();
    if ((data.size() != sizeof(ExceptionReport)) || !context.paramHandles.exception.valid() ||
        !context.paramHandles.process.valid()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    ExceptionReport report;
    memcpy(&report, data.begin(), sizeof(report));

    service_.take(context.paramHandles.exception.take(), context.paramHandles.process.take(),
                  report, parameters.getProgram().cStr(), parameters.getPath().cStr(),
                  parameters.getSession(), parameters.getService());
    context.reply();
    co_return;
  }

  base::rpc::Handled recent(RecentContext context) override {
    const auto &crashes = service_.recent();
    auto list = context.results().initCrashes(static_cast<unsigned>(crashes.size()));
    unsigned index = 0;
    for (const auto &crash : crashes) {
      summarize(list[index++], crash);
    }
    answer(context);
    co_return;
  }

  base::rpc::Handled crash(CrashContext context) override {
    auto identifier = context.params().getIdentifier();
    for (const auto &crash : service_.recent()) {
      if (crash.identifier == identifier) {
        fill(context.results().initCrash(), crash);
        answer(context);
        co_return;
      }
    }
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

private:
  // A reply too large for a message cannot be written, and is failed rather than left unanswered.
  template <typename Context> static void answer(Context &context) {
    if (auto status = context.reply(); status != SystemCallError::kSuccess) {
      context.fail(status);
    }
  }

  static void summarize(::CrashReporter::Summary::Builder into, const Crash &crash) {
    into.setIdentifier(crash.identifier);
    into.setProgram(crash.program.c_str());
    into.setPath(crash.path.c_str());
    into.setProcessId(crash.report.processId);
    into.setThreadId(crash.report.threadId);
    into.setTime(crash.time);
    into.setDescription(describe(crash.report).c_str());
    into.setText(crash.text.c_str());
    into.setDump(crash.dump.c_str());
  }

  // What a reply may hold of a crash's frames, short of base::rpc::kMaxMessageSize by what the
  // estimate below leaves out.
  static constexpr size_t kReplyBudget = 48 * 1024;

  // About what a text takes in a message: a pointer, and its bytes and terminator in words.
  static size_t textBytes(const std::string &text) { return 8 + (text.size() + 8) / 8 * 8; }

  static void fill(::CrashReporter::Crash::Builder into, const Crash &crash) {
    summarize(into.initSummary(), crash);

    size_t used = 0;
    auto modules = into.initModules(static_cast<unsigned>(crash.modules.size()));
    for (unsigned index = 0; index < modules.size(); ++index) {
      const auto &module = crash.modules[index];
      modules[index].setName(module.name.c_str());
      modules[index].setPath(module.path.c_str());
      modules[index].setStart(module.start);
      modules[index].setSize(module.size);
      modules[index].setBase(module.base);
      modules[index].setBuildId(capnp::Data::Reader(module.buildId.data(), module.buildId.size()));
      used += 32 + textBytes(module.name) + textBytes(module.path) + 32;
    }

    // How many frames each thread keeps: as the log gives them, the raising thread's first, while
    // they fit.
    std::vector<size_t> kept(crash.threads.size());
    std::vector<size_t> order;
    for (size_t index = 0; index < crash.threads.size(); ++index) {
      if (crash.threads[index].id == crash.report.threadId) {
        order.insert(order.begin(), index);
      } else {
        order.push_back(index);
      }
    }
    auto shortened = false;
    for (auto index : order) {
      const auto &thread = crash.threads[index];
      auto limit =
          (thread.id == crash.report.threadId) ? kLoggedFramesOfRaiser : kLoggedFramesOfOthers;
      used += 40 + textBytes(thread.name);
      for (const auto &frame : thread.frames) {
        auto cost = 40 + textBytes(frame.module) + textBytes(frame.function);
        if ((kept[index] == limit) || (used + cost > kReplyBudget)) {
          shortened = true;
          break;
        }
        used += cost;
        ++kept[index];
      }
    }
    into.setShortened(shortened);

    auto threads = into.initThreads(static_cast<unsigned>(crash.threads.size()));
    for (unsigned index = 0; index < threads.size(); ++index) {
      const auto &thread = crash.threads[index];
      threads[index].setId(thread.id);
      threads[index].setName(thread.name.c_str());
      threads[index].setStopped(thread.stopped);
      auto frames = threads[index].initFrames(static_cast<unsigned>(kept[index]));
      for (unsigned at = 0; at < frames.size(); ++at) {
        const auto &frame = thread.frames[at];
        frames[at].setPc(frame.pc);
        frames[at].setModule(frame.module.c_str());
        frames[at].setOffset(frame.offset);
        frames[at].setFunction(frame.function.c_str());
        frames[at].setFunctionOffset(frame.functionOffset);
      }
    }
  }

  Reporter &service_;
  bool fromLoader_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, Reporter &service) : executor_(executor), service_(service) {}

  base::rpc::Handled connect(ConnectContext context) override {
    std::erase_if(connections_, [](const auto &connection) {
      return connection.server->finished() && connection.server->idle();
    });

    // The Loader's own opens carry session zero (Provider.connect), and nothing else can.
    Open opened;
    opened.service = std::make_unique<Connection>(service_, context.params().getSession() == 0);
    opened.server = std::make_unique<rpc::CrashReporter::Server>(
        executor_, context.paramHandles.client.take(), *opened.service);
    opened.server->start();
    connections_.push_back(std::move(opened));

    context.reply();
    co_return;
  }

private:
  struct Open {
    std::unique_ptr<Connection> service;
    std::unique_ptr<rpc::CrashReporter::Server> server;
  };

  base::Executor &executor_;
  Reporter &service_;
  std::vector<Open> connections_;
};
} // namespace
} // namespace desktop::crashreporter

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  try {
    desktop::crashreporter::Reporter service(executor);
    desktop::crashreporter::Provider provided(executor, service);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();

    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The crash reporter stopped: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
