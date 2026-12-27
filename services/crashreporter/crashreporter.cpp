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
#include <optional>
#include <service_registry.rpc.h>
#include <string>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>
#include <vector>
#include <window.rpc.h>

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
// is there to offer Debug.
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

// The text report: the system's version, the log's lines with every frame, then the objects that
// were loaded.
std::string textReport(const Crash &crash) {
  struct utsname system = {};
  uname(&system);
  std::string text = std::string(system.version) + " " + system.machine + "\n";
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
  return {crash.identifier, displayName(crash.program), when};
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

class Reporter : public bar::Actions {
public:
  explicit Reporter(base::Executor &executor) : executor_(executor), item_(executor, *this) {}

  // Serves a caller of the bar item's name; see library/bar/README.md.
  void connectItem(base::Channel client) { item_.connect(std::move(client)); }

  void opened(std::string) override {
    for (auto &each : listed_) {
      each.seen = true;
    }
    if (gpuFailure_) {
      gpuFailure_->seen = true;
    }
    publish();
  }

  base::Async<bar::Form> activate(std::string entry) override {
    Named named;
    if (!parse(entry, named)) {
      if (entry == "dismiss-all") {
        for (auto next = held(); next != stopped_.end(); next = held()) {
          release(next->identifier);
        }
        listed_.clear();
        gpuFailure_.reset();
        publish();
      } else if (entry == kGpuDismiss) {
        gpuFailed(false);
      } else if (entry == kGpuDetails) {
        co_return gpuDetailsForm();
      }
      co_return bar::Form{};
    }
    if (named.action == "dismiss") {
      dismiss(named.identifier);
      if (const auto *crash = find(named.identifier)) {
        (void)co_await letGo(crash->session);
      }
      co_return bar::Form{};
    }
    const auto *crash = find(named.identifier);
    if (!crash) {
      co_return bar::Form{};
    }
    if (named.action == "details") {
      co_return detailsForm(*crash);
    }
    if (named.action == "debug") {
      co_return co_await debug(named.identifier);
    }
    co_return bar::Form{};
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

  // See CrashReporter.gpuFailed.
  void gpuFailed(bool failed) {
    gpuFailure_ = failed ? std::optional(GpuFailure{}) : std::nullopt;
    publish();
  }

  const std::deque<Crash> &recent() const { return recent_; }

  // See CrashReporter.letGo.
  base::Async<bool> letGo(uint64_t session) {
    if (!session) {
      co_return false;
    }
    auto stopped = std::ranges::find(stopped_, session, &Stopped::session);
    if (stopped == stopped_.end()) {
      co_return debugger_.valid() && (debugged_ == session);
    }
    auto process = stopped->process;
    if (stopped->held) {
      release(stopped->identifier);
      publish();
    } else {
      stopped->wanted = true;
    }
    (void)co_await base::Awaitable(executor_, process->handle());
    co_return true;
  }

private:
  // The order matters: everything that needs the process is read before anything that may wait,
  // and a service, which other programs may be waiting on, or a helper, whose launcher is, is ended
  // before anything that waits for a file. See services/crashreporter.md#what-happens.
  base::Task handle(std::unique_ptr<Crash> crash, base::Exception exception,
                    base::Process process) {
    capture(process.handle(), *crash);
    if (crash->service || crash->helper) {
      end(*crash, exception);
    } else {
      stopped_.push_back({crash->identifier, crash->session, crash->report, std::move(exception),
                          std::make_shared<base::Process>(std::move(process))});
      co_await tellCompositor(crash->session, crash->identifier);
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

    // An application is held for Debug while the Shell can offer it, unless it is to be opened
    // again, and ended otherwise. The kernel already keeps its other threads suspended, and the
    // exception the raising thread.
    auto stopped = std::ranges::find(stopped_, recent_.back().identifier, &Stopped::identifier);
    if (stopped != stopped_.end()) {
      stopped->held = true;
      if (item_.watched() && !stopped->wanted) {
        executor_.spawn(releaseLater(stopped->identifier));
      } else {
        release(stopped->identifier);
      }
    }

    publish();
    co_return;
  }

  // Has the compositor keep the windows of a program that crashed, before the program ends and they
  // close with it; see services/restore.md.
  base::Async<bool> tellCompositor(uint64_t session, uint64_t identifier) {
    auto opened = co_await base::openService(executor_, "windows");
    if (!opened.ok()) {
      base::logWarning("The compositor could not be told of a crash: %ld.",
                       static_cast<long>(opened.status()));
      co_return false;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::Compositor::kInterfaceId);
    rpc::Compositor::Client compositor(transport);
    transport.start();
    auto request = compositor.programCrashedRequest();
    request.setSession(session);
    request.setCrash(identifier);
    auto answer = co_await request.send();
    transport.stop();
    if (!answer.ok()) {
      base::logWarning("The compositor could not be told of a crash: %ld.",
                       static_cast<long>(answer.status()));
    }
    co_return answer.ok();
  }

  // Ends a process that has been held for long enough, unless Debug gave it to a debugger.
  base::Task releaseLater(uint64_t identifier) {
    auto timer = base::TimerRef::create();
    timer.setAfter(kHoldTime);
    co_await base::Awaitable(executor_, timer.handle());
    release(identifier);
    publish();
  }

  // Ends a crashed process held for Debug, if it still is.
  void release(uint64_t identifier) {
    auto stopped = held(identifier);
    if (stopped == stopped_.end()) {
      return;
    }
    if (const auto *crash = find(identifier)) {
      end(*crash, stopped->exception);
    }
    stopped_.erase(stopped);
  }

  // Gives a held crash to lldb-server, which waits for a debugger on kDebugPort, and answers with
  // where. The crash goes as a crash handler gets it, on a channel lldb-server takes as a startup
  // handle (kCrashStartupHandle), so it can read the process but not resume or change it. The
  // process ends when lldb-server lets it go.
  base::Async<bar::Form> debug(uint64_t identifier) {
    auto stopped = held(identifier);
    const auto *crash = find(identifier);
    if ((stopped == stopped_.end()) || !crash || debugger_.valid()) {
      co_return bar::Form{};
    }
    auto form = debuggingForm(*crash, kDebugPort);
    auto program = crash->program;
    auto processId = crash->report.processId;
    auto taken = std::move(*stopped);
    stopped_.erase(stopped);

    auto pair = base::Channel::create();
    base::CrashHandoff handoff{taken.report, entryOf(*crash)};
    Handle handles[2] = {taken.exception.handle(), taken.process->handle()};
    if (base::channelWrite(pair.first.handle(), &handoff, sizeof(handoff), handles, 2) !=
        SystemCallError::kSuccess) {
      base::logWarning("%s could not be given to a debugger.", program.c_str());
      co_return bar::Form{};
    }
    taken.exception.release();
    taken.process->release();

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
        debugged_ = taken.session;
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

  // What the item shows: the GPU's failure and the crashes not dismissed that are still kept, with
  // Debug for those held while no other is being debugged.
  void publish() {
    std::erase_if(listed_, [this](const Listed &each) { return !find(each.identifier); });
    for (auto &each : listed_) {
      each.debuggable = !debugger_.valid() && (held(each.identifier) != stopped_.end());
    }
    item_.publish(itemState(listed_, gpuFailure_));
  }

  void dismiss(uint64_t identifier) {
    std::erase_if(listed_,
                  [identifier](const Listed &each) { return each.identifier == identifier; });
    publish();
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

  // A crashed application that has not been ended: while its crash is recorded, and then while it
  // is held for Debug.
  struct Stopped {
    uint64_t identifier = 0;
    uint64_t session = 0;
    ExceptionReport report;
    base::Exception exception;
    // Shared with who waits for it to end.
    std::shared_ptr<base::Process> process;
    bool held = false;
    // It is to be opened again, so it is not to be held.
    bool wanted = false;
  };

  // The held application whose crash is `identifier`, and the first held of any.
  std::vector<Stopped>::iterator held(uint64_t identifier) {
    return std::ranges::find_if(stopped_, [identifier](const Stopped &stopped) {
      return stopped.held && (stopped.identifier == identifier);
    });
  }
  std::vector<Stopped>::iterator held() {
    return std::ranges::find(stopped_, true, &Stopped::held);
  }

  base::Executor &executor_;
  SymbolCache symbols_{kKeptSymbolTables};
  std::deque<Crash> recent_;
  std::vector<Stopped> stopped_;

  // lldb-server, while it debugs a crash, and the crashed program's session.
  base::Process debugger_;
  uint64_t debugged_ = 0;

  // The bar item, and the crashes it shows, oldest first.
  bar::Publisher item_;
  std::vector<Listed> listed_;
  std::optional<GpuFailure> gpuFailure_;
  uint64_t lastIdentifier_ = 0;
  bool warnedUnsaved_ = false;
};

// One connection: the Loader's, which gives crashes, or a program's, which lists them or, with
// `crashreporter:gpu`, says whether the GPU failed.
class Connection : public rpc::CrashReporter::Service {
public:
  Connection(Reporter &service, bool fromLoader, bool gpu)
      : service_(service), fromLoader_(fromLoader), gpu_(gpu) {}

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

  base::rpc::Handled letGo(LetGoContext context) override {
    context.results().setCrashed(co_await service_.letGo(context.params().getSession()));
    context.reply();
    co_return;
  }

  base::rpc::Handled gpuFailed(GpuFailedContext context) override {
    if (!gpu_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    service_.gpuFailed(context.params().getFailed());
    context.reply();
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
  bool gpu_;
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
    auto scopes = context.params().getScopes();
    auto gpu = std::any_of(scopes.begin(), scopes.end(), [](auto scope) { return scope == "gpu"; });
    Open opened;
    opened.service =
        std::make_unique<Connection>(service_, context.params().getSession() == 0, gpu);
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
