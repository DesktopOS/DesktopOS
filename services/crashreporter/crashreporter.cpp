/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Crash reporter
 *   Desktop Crash Reporter
 **********************************************************/
#include "capture.h"
#include "item.h"
#include "minidump.h"
#include "record.h"
#include "symbols.h"
#include <algorithm>
#include <bar/publisher.h>
#include <base/exception.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/timer.h>
#include <cerrno>
#include <cinttypes>
#include <crashreporter.rpc.h>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <loader.rpc.h>
#include <memory>
#include <open.rpc.h>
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

// How long a crashed application is held stopped, so Debug can give it to a debugger, when a Shell
// is there to offer Debug: as long as the Shell shows the notice.
constexpr auto kHoldTime = std::chrono::seconds(15);

// Where lldb-server waits for a debugger. One crash is debugged at a time.
constexpr uint16_t kDebugPort = 1234;

// The name the bar item is served under.
constexpr const char *kItemService = "bar.crashreporter";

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

// Removes the files of all but the newest kKeptFiles crashes, by the time and process their names
// hold (happenedBefore). Never the files named `written`, the crash just saved, which a clock set
// back could otherwise make the oldest.
void pruneFiles(const std::string &written) {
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

  std::sort(stems.begin(), stems.end(), happenedBefore);
  stems.erase(std::unique(stems.begin(), stems.end()), stems.end());
  if (stems.size() <= kKeptFiles) {
    return;
  }
  for (size_t index = 0; index < stems.size() - kKeptFiles; ++index) {
    if (stems[index] == written) {
      continue;
    }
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

// What the service's bar item shows of a crash: see item.h.
Listed listed(const Crash &crash) {
  auto seconds = static_cast<time_t>(crash.time);
  struct tm parts{};
  localtime_r(&seconds, &parts);
  char when[16];
  strftime(when, sizeof(when), "%H:%M", &parts);
  return {crash.identifier, displayName(crash.program), when, !crash.service};
}

// Where the crashed program's entry point is, from its file's ELF header, or zero.
uint64_t entryOf(const Crash &crash) {
  for (const auto &module : crash.modules) {
    if (module.path != crash.path) {
      continue;
    }
    uint64_t entry = 0;
    auto descriptor = open(module.path.c_str(), O_RDONLY | O_CLOEXEC);
    if (descriptor >= 0) {
      // e_entry, after the identification, type, machine and version.
      if (pread(descriptor, &entry, sizeof(entry), 24) != static_cast<ssize_t>(sizeof(entry))) {
        entry = 0;
      }
      close(descriptor);
    }
    return entry ? module.base + entry : 0;
  }
  return 0;
}

// The name Restart opens a program by: an installed one's own, which the Open service finds and
// reviews as it does when the launcher opens it, and any other's path.
std::string openedAs(const Crash &crash) {
  for (const auto *installed : {"/Desktop/Apps/", "/User/Apps/"}) {
    if (crash.path.starts_with(installed) && (crash.program.find('/') == std::string::npos)) {
      return crash.program;
    }
  }
  return crash.path;
}

class Reporter : public bar::Actions {
public:
  explicit Reporter(base::Executor &executor) : executor_(executor), item_(executor, *this) {}

  // Serves a caller of the bar item's name; see library/bar/README.md.
  void connectItem(base::Channel client) { item_.connect(std::move(client)); }

  base::Async<bar::Form> activate(std::string entry) override {
    Named named;
    if (!parse(entry, named)) {
      if (entry == "dismiss-all") {
        while (!held_.empty()) {
          release(held_.front().identifier);
        }
        listed_.clear();
        publish();
      }
      co_return bar::Form{};
    }
    if (named.action == "dismiss") {
      release(named.identifier);
      dismiss(named.identifier);
      co_return bar::Form{};
    }
    const auto *crash = find(named.identifier);
    if (!crash) {
      co_return bar::Form{};
    }
    if (named.action == "details") {
      co_return detailsForm(*crash, !crash->service);
    }
    if (named.action == "restart") {
      release(named.identifier);
      co_return co_await restart(*crash);
    }
    if (named.action == "debug") {
      co_return co_await debug(named.identifier);
    }
    co_return bar::Form{};
  }

  // Details' button restarts the program it describes.
  base::Async<bar::Form> submit(std::string form, std::vector<bar::Value>) override {
    Named named;
    const auto *crash = parse(form, named) ? find(named.identifier) : nullptr;
    if (!crash || crash->service) {
      co_return bar::Form{};
    }
    release(named.identifier);
    co_return co_await restart(*crash);
  }

  // Takes a crash the Loader gave; see CrashReporter.crashed.
  void take(base::Exception exception, base::Process process, const ExceptionReport &report,
            std::string program, std::string path, uint64_t session, bool service, bool helper) {
    auto crash = std::make_unique<Crash>();
    crash->identifier = ++lastIdentifier_;
    crash->program = std::move(program);
    crash->path = std::move(path);
    crash->session = session;
    crash->service = service;
    crash->helper = helper;
    crash->report = report;

    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    crash->time = now.tv_sec;

    executor_.spawn(handle(std::move(crash), std::move(exception), std::move(process)));
  }

  const std::deque<Crash> &recent() const { return recent_; }

private:
  // The order matters: everything that needs the process is read before anything that may wait,
  // and a service, which other programs may be waiting on, or a helper, whose launcher is, is ended
  // before anything that waits for a file. See services/crashreporter.md#what-happens.
  base::Task handle(std::unique_ptr<Crash> crash, base::Exception exception,
                    base::Process process) {
    capture(process.handle(), *crash);
    if (crash->service || crash->helper) {
      end(*crash, exception);
    }

    name(*crash, symbols_);
    for (const auto &line : describe(*crash, kLoggedFramesOfRaiser, kLoggedFramesOfOthers)) {
      base::logWarning("%s", line.c_str());
    }
    save(*crash);

    crash->memory.clear();
    crash->memory.shrink_to_fit();
    auto helper = crash->helper;
    if (!helper) {
      listed_.push_back(listed(*crash));
    }
    recent_.push_back(std::move(*crash));
    if (recent_.size() > kKeptCrashes) {
      recent_.pop_front();
    }

    // A helper's launcher shows what its crash means, so the desktop shows nothing of it.
    if (helper) {
      co_return;
    }

    // An application is held for Debug while the Shell can offer it, and ended otherwise. The
    // kernel already keeps its other threads suspended, and the exception the raising thread.
    const auto &kept = recent_.back();
    if (!kept.service && item_.watched()) {
      held_.push_back({kept.identifier, kept.report, std::move(exception), std::move(process)});
      executor_.spawn(releaseLater(kept.identifier));
    } else if (!kept.service) {
      end(kept, exception);
    }

    // On the desktop: the item, and a notice of the crash.
    publish();
    item_.announce();
    co_return;
  }

  // Ends a held process its notice is over for, unless Debug gave it to a debugger.
  base::Task releaseLater(uint64_t identifier) {
    auto timer = base::TimerRef::create();
    timer.setAfter(kHoldTime);
    co_await base::Awaitable(executor_, timer.handle());
    release(identifier);
    publish();
  }

  // Ends a crashed process held for Debug, if it still is.
  void release(uint64_t identifier) {
    auto held = std::ranges::find(held_, identifier, &Held::identifier);
    if (held == held_.end()) {
      return;
    }
    if (const auto *crash = find(identifier)) {
      end(*crash, held->exception);
    }
    held_.erase(held);
  }

  // Gives a held crash to lldb-server, which waits for a debugger on kDebugPort, and answers with
  // where. The crash goes as a crash handler gets it, on a channel lldb-server takes as a startup
  // handle (kCrashStartupHandle), so it can read the process but not resume or change it. The
  // process ends when lldb-server lets it go.
  base::Async<bar::Form> debug(uint64_t identifier) {
    auto held = std::ranges::find(held_, identifier, &Held::identifier);
    const auto *crash = find(identifier);
    if ((held == held_.end()) || !crash || debugger_.valid()) {
      co_return bar::Form{};
    }
    auto form = debuggingForm(*crash, kDebugPort);
    auto program = crash->program;
    auto processId = crash->report.processId;
    auto taken = std::move(*held);
    held_.erase(held);

    auto pair = base::Channel::create();
    base::CrashHandoff handoff{taken.report, entryOf(*crash)};
    Handle handles[2] = {taken.exception.handle(), taken.process.handle()};
    if (base::channelWrite(pair.first.handle(), &handoff, sizeof(handoff), handles, 2) !=
        SystemCallError::kSuccess) {
      base::logWarning("%s could not be given to a debugger.", program.c_str());
      co_return bar::Form{};
    }
    taken.exception.release();
    taken.process.release();

    auto status = SystemCallError::kSuccess;
    auto opened = co_await base::openService(executor_, "loader");
    if (opened.ok()) {
      base::rpc::Client transport(executor_, opened.handles.service.take(),
                                  rpc::Loader::kInterfaceId);
      rpc::Loader::Client loader(transport);
      transport.start();
      auto request = loader.launchRequest();
      request.setName("lldb-server");
      const std::string arguments[] = {"lldb-server", "gdbserver",
                                       "*:" + std::to_string(kDebugPort), "--attach",
                                       std::to_string(processId)};
      auto list = request.initArguments(static_cast<unsigned>(std::size(arguments)));
      for (unsigned index = 0; index < list.size(); ++index) {
        list.set(index, arguments[index].c_str());
      }
      request.initHandleIds(1).set(0, base::kCrashStartupHandle);
      request.handles.handles.emplace_back(
          base::OwnedHandle(Handle(static_cast<uint64_t>(pair.second.release()))));
      auto launched = co_await request.send();
      status = launched.status();
      if (launched.ok()) {
        debugger_ = launched.handles.process.take();
        executor_.spawn(watchDebugger());
      }
      transport.stop();
    } else {
      status = opened.status();
    }

    // Failing, the channel closes with the crash in it, which ends the process.
    publish();
    if (status != SystemCallError::kSuccess) {
      base::logWarning("lldb-server could not be started for %s: %ld.", program.c_str(),
                       static_cast<long>(status));
      co_return bar::Form{};
    }
    co_return form;
  }

  // Waits for lldb-server to end, which ends the process it debugged, so Debug can be offered
  // again.
  base::Task watchDebugger() {
    co_await base::Awaitable(executor_, debugger_.handle());
    debugger_ = {};
    publish();
  }

  const Crash *find(uint64_t identifier) const {
    for (const auto &crash : recent_) {
      if (crash.identifier == identifier) {
        return &crash;
      }
    }
    return nullptr;
  }

  // What the item shows: the crashes not dismissed that are still kept, with Debug for those held
  // while no other is being debugged.
  void publish() {
    std::erase_if(listed_, [this](const Listed &each) { return !find(each.identifier); });
    for (auto &each : listed_) {
      each.debuggable = !debugger_.valid() && (std::ranges::find(held_, each.identifier,
                                                                 &Held::identifier) != held_.end());
    }
    item_.publish(itemState(listed_));
  }

  void dismiss(uint64_t identifier) {
    std::erase_if(listed_,
                  [identifier](const Listed &each) { return each.identifier == identifier; });
    publish();
  }

  // Opens the crashed program again, as the launcher would, and takes it off the item. A dialog
  // saying so if it could not.
  base::Async<bar::Form> restart(const Crash &crash) {
    auto name = openedAs(crash);
    auto identifier = crash.identifier;
    auto status = SystemCallError::kSuccess;
    auto opened = co_await base::openService(executor_, "open");
    if (opened.ok()) {
      base::rpc::Client transport(executor_, opened.handles.service.take(),
                                  rpc::Open::kInterfaceId);
      rpc::Open::Client broker(transport);
      transport.start();
      auto request = broker.commandRequest();
      request.initArguments(1).set(0, name.c_str());
      request.setTerminal(true);
      status = (co_await request.send()).status();
      transport.stop();
    } else {
      status = opened.status();
    }

    if (status == SystemCallError::kSuccess) {
      dismiss(identifier);
      co_return bar::Form{};
    }
    base::logWarning("Restarting %s failed: %ld.", name.c_str(), static_cast<long>(status));
    bar::Form form;
    form.identifier = "failed-" + std::to_string(identifier);
    form.title = "Restart";
    bar::Field field;
    field.identifier = "note";
    field.label = displayName(name) + " could not be started again.";
    form.fields.push_back(std::move(field));
    co_return form;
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

    auto name = fileStem(crash);
    auto stem = std::string(kDirectory) + "/" + name;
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
    pruneFiles(name);
  }

  // Once, since a machine without a user volume says the same for every crash.
  void warnUnsaved(const Crash &crash) {
    if (!warnedUnsaved_) {
      warnedUnsaved_ = true;
      base::logWarning("The report of %s's crash could not be written in %s: %s.",
                       crash.program.c_str(), kDirectory, strerror(errno));
    }
  }

  // A crashed application held stopped for Debug.
  struct Held {
    uint64_t identifier;
    ExceptionReport report;
    base::Exception exception;
    base::Process process;
  };

  base::Executor &executor_;
  SymbolCache symbols_{kKeptSymbolTables};
  std::deque<Crash> recent_;
  std::vector<Held> held_;

  // lldb-server, while it debugs a crash.
  base::Process debugger_;

  // The bar item, and the crashes it shows, oldest first.
  bar::Publisher item_;
  std::vector<Listed> listed_;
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
                  parameters.getSession(), parameters.getService(), parameters.getHelper());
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
    into.setDescription(whatHappened(crash).c_str());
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

    if (context.params().getService() == kItemService) {
      service_.connectItem(context.paramHandles.client.take());
      context.reply();
      co_return;
    }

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
