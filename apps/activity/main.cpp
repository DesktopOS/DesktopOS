/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Activity
 *   Desktop Applications
 **********************************************************/
#include "model.h"
#include "reader.h"
#include <algorithm>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/spawn.h>
#include <base/system/object.h>
#include <base/timer.h>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <open.capnp.h>
#include <open.rpc.h>
#include <open/instance.h>
#include <open/intent.h>
#include <optional>
#include <set>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <text.h>
#include <tuple>
#include <ui/appearance.h>
#include <ui/host.h>
#include <ui/launcher/menu.h>
#include <ui/settings/window.h>

// Activity: what the machine is doing, in a window. See apps/activity/README.md.
namespace desktop::activity {
namespace {

// The pages, in the order of their tabs, by the key the activity: scheme and the commands name them
// by.
const std::vector<ui::TabPage> kPages = {{"processes", "Processes"}, {"processor", "Processor"},
                                         {"memory", "Memory"},       {"gpu", "GPU"},
                                         {"power", "Power"},         {"sensors", "Sensors"}};

// The scheme that opens Activity on a page: activity:memory.
constexpr std::string_view kScheme = "activity:";

// The page an activity: URL names, or empty for none.
std::string pageOf(std::string_view url) {
  if (!url.starts_with(kScheme)) {
    return {};
  }
  auto page = url.substr(kScheme.size());
  for (const auto &each : kPages) {
    if (each.key == page) {
      return each.key;
    }
  }
  return {};
}

// How long a reading waits after the last, from the settings, kept to what they allow.
constexpr double kDefaultInterval = 1, kShortest = 0.5, kLongest = 10;
// In a smoke run, so the pages are drawn with readings to show without a long wait.
constexpr double kSmokeInterval = 0.2;

// ---- Text ----

// A share from 0 to 1 as a percentage: a decimal below ten, where a tenth of a percent still says
// something, and whole numbers above.
std::string percent(float share) {
  char text[16];
  auto value = static_cast<double>(share) * 100;
  if (value < 9.95) {
    std::snprintf(text, sizeof(text), "%.1f%%", value);
  } else {
    std::snprintf(text, sizeof(text), "%.0f%%", value);
  }
  return text;
}
std::string watts(float value) {
  char text[24];
  std::snprintf(text, sizeof(text), "%.1f W", static_cast<double>(value));
  return text;
}
std::string bytes(uint64_t value) { return stats::text::formatBytes(value); }

// A limit on the watts drawn, and what they are averaged over: "15.0 W over 28 s".
std::string powerLimit(const SystemPowerLimit &limit) {
  auto text = watts(static_cast<float>(limit.milliwatts) / 1000.0f);
  if (limit.windowMilliseconds >= 1000) {
    char window[32];
    std::snprintf(window, sizeof(window), " over %.3g s", limit.windowMilliseconds / 1000.0);
    text += window;
  } else if (limit.windowMilliseconds) {
    text += " over " + std::to_string(limit.windowMilliseconds) + " ms";
  }
  return text;
}

// A sensor's value in its unit, or nothing for one that answers in words.
std::string measured(stats::SensorKind kind, int64_t value) {
  switch (kind) {
  case stats::SensorKind::kTemperature:
    return std::to_string(std::lround(static_cast<double>(value) / 1000)) + " \u00b0C";
  case stats::SensorKind::kFan:
    return std::to_string(value) + " RPM";
  case stats::SensorKind::kDuration:
    return stats::text::formatDuration(static_cast<uint64_t>(value) * 1'000'000);
  case stats::SensorKind::kCount:
    return std::to_string(value);
  case stats::SensorKind::kState:
    break;
  }
  return {};
}

// Whether a sensor's value goes up and down, so that its least, its most and a graph say something.
bool varies(stats::SensorKind kind) {
  return kind == stats::SensorKind::kTemperature || kind == stats::SensorKind::kFan;
}

// How long a battery has left, or until it is full: "2 h 34 min", "45 min".
std::string remaining(uint32_t seconds) {
  auto minutes = (seconds + 30) / 60;
  if (minutes < 60) {
    return std::to_string(minutes) + " min";
  }
  return std::to_string(minutes / 60) + " h " + std::to_string(minutes % 60) + " min";
}
std::string number(uint64_t value) { return std::to_string(value); }

// A ring's name as a caption: "Graphics ring".
std::string capitalized(std::string name) {
  if (!name.empty()) {
    name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
  }
  return name;
}

const char *stateName(stats::Lifecycle state) {
  switch (state) {
  case stats::Lifecycle::kRunning:
    return "Running";
  case stats::Lifecycle::kExiting:
    return "Exiting";
  case stats::Lifecycle::kExited:
    return "Exited";
  }
  return "";
}
const char *stateName(stats::ThreadState state) {
  switch (state) {
  case stats::ThreadState::kStarting:
    return "Starting";
  case stats::ThreadState::kReady:
    return "Ready";
  case stats::ThreadState::kRunning:
    return "Running";
  case stats::ThreadState::kWaiting:
    return "Waiting";
  case stats::ThreadState::kEnding:
    return "Ending";
  }
  return "";
}

// A graph's top for values in watts: the next of 5, 10, 20, 50, 100 and so on above the highest,
// so the graph rescales in steps rather than with every reading.
float wattsCeiling(float highest) {
  for (float top : {5.0f, 10.0f, 20.0f, 50.0f, 100.0f, 200.0f, 500.0f}) {
    if (highest <= top) {
      return top;
    }
  }
  return std::ceil(highest / 1000.0f) * 1000.0f;
}

// ---- The window ----

class Activity {
  // Counts a coroutine of this application's, so stopping waits for it.
  struct Work {
    Activity &owner;
    explicit Work(Activity &owner) : owner(owner) { ++owner.work_; }
    ~Work() {
      --owner.work_;
      owner.stopIfIdle();
    }
  };

public:
  Activity(base::Executor &executor, std::string page, bool smoke)
      : executor_(executor), smoke_(smoke),
        host(
            executor, [this] { return view(); }, fonts_, pictures_, appearance_.current().colors,
            hostOptions()),
        menu_(executor, host.window(), commands_, appearance_.current(),
              {.program = "Activity", .idle = [this] { stopIfIdle(); }}) {
    page_.set(page.empty() ? kPages.front().key : page);
    commands_.declare([this] { return commands(); });
  }

  int result = 0;

  base::Task start() {
    Work held(*this);
    settings::Diagnostic error;
    settings_ = settings::domain::openApplication(error);
    if (!settings_) {
      base::logWarning("Activity's settings could not be read: %s.", error.format().c_str());
    }
    ui::rebind(commands_, settings_.get(), "Activity");
    auto opened = co_await host.window().open("Activity");
    if (!running_) {
      co_return;
    }
    if (!opened) {
      fail("Could not open a window.");
      co_return;
    }
    if (!fonts_.open(appearance_.current())) {
      fail("Could not load the window's font.");
      co_return;
    }
    appearance_.follow(executor_, [this] {
      if (running_) {
        fonts_.restyle(appearance_.current());
        menu_.restyle();
        host.invalidate();
      }
    });
    if (settings_) {
      settings_->subscribe(
          "", [this](std::string_view, const settings::Value *, const settings::Value *) {
            if (running_) {
              ui::rebind(commands_, settings_.get(), "Activity");
              commands_.refresh();
              // The next reading waits the new interval; this one is taken at once.
              soon();
            }
          });
      watcher_ = std::make_unique<settings::Watcher>(
          executor_, *settings_, settings::Roots{}, "apps.activity",
          [](const settings::Diagnostic &failure) {
            base::logWarning("Activity's settings were not reloaded: %s.",
                             failure.format().c_str());
          });
    }
    if (!host.start()) {
      co_return;
    }
    if (const auto *tabs = host.tree().find("tabs")) {
      host.tree().focusOn(tabs->id);
    }
    reader_.start();
    executor_.spawn(sampling());
  }

  // Another opening of the application, which the instance running is given: shows the page its
  // URL names, if any, and brings the window forward.
  void opened(const open::Opening &opening) {
    if (auto page = pageOf(opening.intent.url); !page.empty()) {
      show(page);
    }
    executor_.spawn(activating());
  }

  void stop() {
    running_ = false;
    lifetime_.cancel();
    reader_.stop();
    if (timer_.handle().isValid()) {
      timer_.close();
    }
    menu_.stop();
    watcher_.reset();
    host.stop();
    stopIfIdle();
  }
  void close() { host.close(); }
  bool drained() const { return work_ == 0 && host.idle() && menu_.idle(); }

private:
  ui::WindowHost::Options hostOptions() {
    ui::WindowHost::Options options;
    options.name = "Activity";
    options.padding = 0;
    options.tooltips = true;
    options.intercept = [this](const window::Event &event) { return menu_.accept(event); };
    options.commands = &commands_;
    options.ended = [this](ui::WindowHost::End end) {
      if (end != ui::WindowHost::End::Closed) {
        result = 1;
      }
      stop();
    };
    options.idle = [this] { stopIfIdle(); };
    options.presented = [this] { presented(); };
    return options;
  }

  base::Task activating() {
    Work held(*this);
    if (running_) {
      (void)co_await host.window().activate();
    }
  }

  // A smoke run draws each page once it has two readings to show, with the first process's threads
  // shown on the Processes page and the sensors read on theirs, and then ends.
  void presented() {
    if (!smoke_ || !model_.ready()) {
      return;
    }
    if (!smoked_) {
      smoked_ = true;
      if (!rows_.empty()) {
        disclose(0, true);
      }
      return;
    }
    auto page = page_.get();
    // The threads shown come with the reading the disclosure asked for.
    if (page == kPages.front().key && !expanded_.empty() && !model_.threadsOf(*expanded_.begin())) {
      return;
    }
    if (page == "sensors" && !model_.sensors()) {
      return;
    }
    for (size_t index = 0; index + 1 < kPages.size(); ++index) {
      if (kPages[index].key == page) {
        show(kPages[index + 1].key);
        return;
      }
    }
    stop();
  }

  // ---- Readings ----

  double interval() const {
    if (smoke_) {
      return kSmokeInterval;
    }
    if (settings_) {
      if (const auto *value = settings_->get("interval"); value && value->isNumber()) {
        return std::clamp(value->asNumber(), kShortest, kLongest);
      }
    }
    return kDefaultInterval;
  }

  base::Task sampling() {
    Work held(*this);
    timer_ = base::Timer::create();
    while (running_) {
      hurried_ = false;
      auto page = page_.get();
      auto sample = co_await reader_.read(
          executor_,
          {.threadsOf = expanded_, .package = page == "power", .sensors = page == "sensors"});
      if (!running_ || !sample) {
        co_return;
      }
      sampled(std::move(*sample));
      timer_.setAfter(
          std::chrono::microseconds(hurried_ ? 0 : static_cast<int64_t>(interval() * 1e6)));
      auto outcome = co_await base::Awaitable(executor_, timer_.handle());
      if (!running_ || outcome != SystemCallError::kSuccess) {
        co_return;
      }
    }
  }

  // Takes the next reading now rather than at the end of the interval, as showing a process's
  // threads or another page does, or once the one being taken is done.
  void soon() {
    hurried_ = true;
    if (running_ && timer_.handle().isValid()) {
      timer_.setAfter(std::chrono::nanoseconds(0));
    }
  }

  void sampled(Sample sample) {
    model_.add(std::move(sample));
    // A process that ended takes its shown threads with it.
    std::set<uint64_t> live;
    for (const auto &use : model_.processes()) {
      live.insert(use.process.id);
    }
    std::erase_if(expanded_, [&](uint64_t process) { return !live.contains(process); });
    arrange();
    arrangeSensors();
    host.invalidate();
  }

  // ---- Processes ----

  struct Row {
    ui::TableRow shown;
    uint64_t process = 0;
    bool thread = false;
    // A process in the guest `process` runs, which Activity cannot end.
    bool guest = false;
  };

  // The rows the Processes page shows: the processes in the sort's order, each with its threads
  // beneath it while they are shown, sorted the same way where the column applies to them. The
  // selection stays on the row it was on.
  void arrange() {
    auto sort = sort_.get();
    auto descending = sort.descending;
    auto key = sort.column;
    auto byName = [](const std::string &a, const std::string &b) {
      return std::lexicographical_compare(
          a.begin(), a.end(), b.begin(), b.end(),
          [](char x, char y) { return std::tolower(x) < std::tolower(y); });
    };
    // Shares compared as they are shown, to a tenth of a percent, so rows that read the same do not
    // trade places with every reading.
    auto shareOf = [](const std::optional<float> &share) {
      return share ? std::lround(*share * 1000) : -1L;
    };

    std::vector<const ProcessUse *> processes;
    for (const auto &use : model_.processes()) {
      processes.push_back(&use);
    }
    std::stable_sort(
        processes.begin(), processes.end(), [&](const ProcessUse *a, const ProcessUse *b) {
          const auto &p = a->process;
          const auto &q = b->process;
          int order = 0;
          if (key == "name") {
            order = byName(p.name, q.name) ? -1 : byName(q.name, p.name) ? 1 : 0;
          } else if (key == "state") {
            order = std::strcmp(stateName(p.state), stateName(q.state));
          } else if (key == "cpu") {
            auto x = shareOf(a->share), y = shareOf(b->share);
            order = x < y ? -1 : x > y ? 1 : 0;
          } else if (key == "time") {
            order = p.processorMicroseconds < q.processorMicroseconds   ? -1
                    : p.processorMicroseconds > q.processorMicroseconds ? 1
                                                                        : 0;
          } else if (key == "memory") {
            order = p.ownedPages < q.ownedPages ? -1 : p.ownedPages > q.ownedPages ? 1 : 0;
          } else if (key == "threads") {
            order = p.threads < q.threads ? -1 : p.threads > q.threads ? 1 : 0;
          }
          if (order != 0) {
            return descending ? order > 0 : order < 0;
          }
          // Rows that read the same go by name, and then in the order they were made, which holds
          // still whichever way the column is sorted.
          if (byName(p.name, q.name) || byName(q.name, p.name)) {
            return byName(p.name, q.name);
          }
          return p.id < q.id;
        });

    auto pageSize = model_.latest().memory.pageSize;
    rows_.clear();
    for (const auto *use : processes) {
      const auto &process = use->process;
      Row row;
      row.process = process.id;
      row.shown.identity = "p" + number(process.id);
      row.shown.cells = {process.name,
                         number(process.id),
                         stateName(process.state),
                         use->share ? percent(*use->share) : std::string(),
                         stats::text::formatDuration(process.processorMicroseconds),
                         bytes(process.ownedPages * pageSize),
                         number(process.threads)};
      auto open = expanded_.contains(process.id);
      row.shown.disclosure = process.threads
                                 ? (open ? ui::Disclosure::Open : ui::Disclosure::Closed)
                                 : ui::Disclosure::None;
      rows_.push_back(std::move(row));
      if (!open) {
        continue;
      }
      const auto *threads = model_.threadsOf(process.id);
      if (!threads) {
        continue;
      }
      std::vector<const ThreadUse *> sorted;
      for (const auto &thread : *threads) {
        sorted.push_back(&thread);
      }
      std::stable_sort(sorted.begin(), sorted.end(), [&](const ThreadUse *a, const ThreadUse *b) {
        const auto &t = a->thread;
        const auto &u = b->thread;
        int order = 0;
        if (key == "name") {
          order = byName(t.name, u.name) ? -1 : byName(u.name, t.name) ? 1 : 0;
        } else if (key == "state") {
          order = std::strcmp(stateName(t.state), stateName(u.state));
        } else if (key == "cpu") {
          auto x = shareOf(a->share), y = shareOf(b->share);
          order = x < y ? -1 : x > y ? 1 : 0;
        } else if (key == "time") {
          order = t.processorMicroseconds < u.processorMicroseconds   ? -1
                  : t.processorMicroseconds > u.processorMicroseconds ? 1
                                                                      : 0;
        }
        if (order != 0) {
          return descending ? order > 0 : order < 0;
        }
        return t.id < u.id;
      });
      for (const auto *use : sorted) {
        const auto &thread = use->thread;
        Row line;
        line.process = process.id;
        line.thread = true;
        line.shown.depth = 1;
        line.shown.identity = "t" + number(thread.id);
        line.shown.cells = {thread.name.empty() ? "Thread" : thread.name,
                            number(thread.id),
                            stateName(thread.state),
                            use->share ? percent(*use->share) : std::string(),
                            stats::text::formatDuration(thread.processorMicroseconds),
                            std::string(),
                            std::string()};
        rows_.push_back(std::move(line));
      }

      const auto *guest = model_.guestOf(process.id);
      const auto *inGuest = model_.guestProcessesOf(process.id);
      if (!guest || !inGuest) {
        continue;
      }
      std::vector<const GuestProcessUse *> listed;
      for (const auto &use : *inGuest) {
        listed.push_back(&use);
      }
      std::stable_sort(listed.begin(), listed.end(),
                       [&](const GuestProcessUse *a, const GuestProcessUse *b) {
                         const auto &p = a->process;
                         const auto &q = b->process;
                         int order = 0;
                         if (key == "name") {
                           order = byName(p.name, q.name) ? -1 : byName(q.name, p.name) ? 1 : 0;
                         } else if (key == "cpu") {
                           auto x = shareOf(a->share), y = shareOf(b->share);
                           order = x < y ? -1 : x > y ? 1 : 0;
                         } else if (key == "time") {
                           order = p.processorMicroseconds < q.processorMicroseconds   ? -1
                                   : p.processorMicroseconds > q.processorMicroseconds ? 1
                                                                                       : 0;
                         } else if (key == "memory") {
                           order = p.residentBytes < q.residentBytes   ? -1
                                   : p.residentBytes > q.residentBytes ? 1
                                                                       : 0;
                         }
                         if (order != 0) {
                           return descending ? order > 0 : order < 0;
                         }
                         return p.id < q.id;
                       });
      for (const auto *use : listed) {
        const auto &inside = use->process;
        Row line;
        line.process = process.id;
        line.guest = true;
        line.shown.depth = 1;
        line.shown.identity = "l" + number(process.id) + "." + number(inside.id);
        line.shown.cells = {inside.name,
                            number(inside.id),
                            guest->paused ? "Paused" : "In " + guest->name,
                            use->share ? percent(*use->share) : std::string(),
                            stats::text::formatDuration(inside.processorMicroseconds),
                            bytes(inside.residentBytes),
                            std::string()};
        rows_.push_back(std::move(line));
      }
    }

    std::optional<size_t> selected;
    for (size_t index = 0; index < rows_.size(); ++index) {
      if (rows_[index].shown.identity == selectedIdentity_) {
        selected = index;
      }
    }
    selected_.set(selected);
  }

  // Shows or hides a process's threads, which the next reading, taken at once, brings.
  void disclose(size_t index, bool open) {
    if (index >= rows_.size() || rows_[index].thread || rows_[index].guest) {
      return;
    }
    auto process = rows_[index].process;
    if (open) {
      expanded_.insert(process);
      soon();
    } else {
      expanded_.erase(process);
    }
    arrange();
    host.invalidate();
  }

  // The selection, by what the row is rather than where, so it stays on a process as the rows move.
  void remember() {
    auto index = selected_.get();
    selectedIdentity_ = index && *index < rows_.size() ? rows_[*index].shown.identity : "";
    commands_.refresh();
  }

  // ---- Ending a process ----

  // The process the selected row is, or a thread row's process, while the Processes page shows it.
  // Not the kernel, which no program ends.
  struct Chosen {
    uint64_t id = 0;
    std::string name;
  };
  std::optional<Chosen> chosen() const {
    auto index = selected_.get();
    if (page_.get() != "processes" || !index || *index >= rows_.size() || rows_[*index].guest) {
      return std::nullopt;
    }
    auto id = rows_[*index].process;
    for (const auto &use : model_.processes()) {
      if (use.process.id == id && !use.process.system) {
        return Chosen{id, use.process.name};
      }
    }
    return std::nullopt;
  }

  // Asks whether to end the selected process, which endProcess() then does.
  void confirmEnd(bool force) {
    if (auto process = chosen()) {
      ending_ = Ending{*process, force};
      host.invalidate();
    }
  }

  // Asks the Loader to end it: by a request to terminate, which a program may catch to stop
  // cleanly and which ends one that does not, or outright. See
  // library/loader.md#ending-a-chosen-program.
  base::Task endProcess(Chosen process, bool force) {
    Work held(*this);
    auto opened = co_await base::openService(executor_, "loader");
    auto status = opened.status();
    if (opened.ok()) {
      base::rpc::Client transport(executor_, opened.handles.service.take(),
                                  rpc::Loader::kInterfaceId);
      rpc::Loader::Client loader(transport);
      transport.start();
      auto request = loader.signalRequest();
      request.setProcess(process.id);
      request.setEvents(force ? 0 : kSignalTerminate);
      request.setEnd(force);
      auto answer = co_await request.send();
      transport.stop();
      status = answer.ok() ? SystemCallError::kSuccess : answer.status();
    }

    // One that ended meanwhile is what was asked for.
    if (status != SystemCallError::kSuccess && status != SystemCallError::kNotFound) {
      refusal_ = status == SystemCallError::kAccessDenied
                     ? process.name + " cannot be ended: the system needs it."
                     : process.name + " could not be ended (" +
                           std::to_string(static_cast<long>(status)) + ").";
      base::logWarning("Ending %s (%llu) failed: %ld.", process.name.c_str(),
                       static_cast<unsigned long long>(process.id), static_cast<long>(status));
      host.invalidate();
    }
    soon();
  }

  // The question ending asks, and what refused an end.
  void endingDialogs(ui::Element &root) {
    if (ending_) {
      auto cancel = ui::Action{lifetime_.token(), [this] {
                                 ending_.reset();
                                 host.invalidate();
                               }};
      const auto &[process, force] = *ending_;
      auto named = process.name + " (" + number(process.id) + ")";
      auto question = ui::paragraph(
          "question",
          force ? "Force " + named + " to end? It stops immediately and loses any unsaved work."
                : "End " + named +
                      "? It is asked to quit and can save its work first. A program that ignores "
                      "the request stops immediately.");
      auto title = force ? "Force End" : "End";
      auto buttons = ui::row(
          "answer", {ui::spacer("gap"),
                     ui::defaultButton("end", title,
                                       {lifetime_.token(),
                                        [this] {
                                          auto [process, force] = *std::exchange(ending_, {});
                                          executor_.spawn(endProcess(std::move(process), force));
                                          host.invalidate();
                                        }}),
                     ui::button("keep", "Cancel", cancel)});
      auto dialog = ui::dialog("ending", force ? "Force End Process" : "End Process",
                               ui::column("confirm", {std::move(question), std::move(buttons)}),
                               380, 96 + 4 * fonts_.growth(), cancel);
      dialog.focus = true;
      dialog.escape = true;
      root.popups.push_back(std::move(dialog));
    }
    if (refusal_) {
      auto dismiss = ui::Action{lifetime_.token(), [this] {
                                  refusal_.reset();
                                  host.invalidate();
                                }};
      auto dialog = ui::dialog(
          "refused", "Activity",
          ui::column("refusal", {ui::paragraph("reason", *refusal_),
                                 ui::row("answer", {ui::spacer("gap"),
                                                    ui::defaultButton("ok", "OK", dismiss)})}),
          380, 80 + 3 * fonts_.growth(), dismiss);
      dialog.focus = true;
      dialog.escape = true;
      root.popups.push_back(std::move(dialog));
    }
  }

  // The keys a command has now, as a context menu row shows them.
  std::string keys(std::string_view id) const {
    const auto *command = commands_.find(id);
    return command ? commands_.chord(*command).text() : std::string();
  }

  // The table's context menu: ending the process selected.
  std::vector<ui::Element> processMenu() {
    auto act = [this](bool force) {
      return ui::Action{lifetime_.token(), [this, force] { confirmEnd(force); }};
    };
    auto can = chosen().has_value();
    return {ui::menuItem("end-process", "End Process\u2026", act(false), can, ui::MenuMark::None,
                         keys("end-process")),
            ui::menuItem("force-end-process", "Force End Process\u2026", act(true), can,
                         ui::MenuMark::None, keys("force-end-process"))};
  }

  ui::Element processesPage() {
    ui::Table table;
    table.columns = {
        {"name", "Name", ui::fill()},
        {"id", "ID", ui::fixed(56), true, true},
        {"state", "State", ui::fixed(68)},
        {"cpu", "CPU", ui::fixed(56), true, true},
        {"time", "CPU Time", ui::fixed(76), true, true},
        {"memory", "Memory", ui::fixed(76), true, true},
        {"threads", "Threads", ui::fixed(60), true, true},
    };
    table.count = rows_.size();
    table.row = [this](size_t index) {
      return index < rows_.size() ? rows_[index].shown : ui::TableRow{};
    };
    table.selected = selected_.bind();
    table.sort = sort_.bind();
    table.widths = widths_.bind();
    table.contents = "processes";
    table.outline = true;
    table.disclose = [this](size_t index, bool open) { disclose(index, open); };
    table.menu = [this](std::optional<size_t>) { return processMenu(); };
    table.selectionChanged = {lifetime_.token(), [this] { remember(); }};
    table.sorted = {lifetime_.token(), [this] {
                      arrange();
                      host.invalidate();
                    }};
    auto element = ui::table("processes", std::move(table));
    element.height = ui::fill();
    return element;
  }

  // ---- The other pages ----

  // A heading and, at the right of the line, what it reads now.
  static ui::Element headed(std::string key, std::string heading, std::string reading) {
    auto now = ui::label("now", std::move(reading), ui::LabelStyle::Tabular);
    now.width = ui::content();
    return ui::row(
        std::move(key),
        {ui::label("heading", std::move(heading), ui::LabelStyle::Heading), std::move(now)});
  }

  // How wide a meter in a grid of figures is, with its reading after it.
  static constexpr float kMeterWidth = 200;

  // A caption and what it says, as a row of a grid of figures.
  static ui::Element figure(std::string key, std::string caption, std::string value) {
    return ui::labelled(std::move(key), ui::label("caption", std::move(caption)),
                        {ui::label("value", std::move(value), ui::LabelStyle::Tabular)});
  }

  // A history drawn across a graph of kHistory readings.
  static ui::Element history(std::string key, std::string name, const History &values, float height,
                             float maximum = 1, std::string reading = {},
                             std::optional<uint32_t> color = std::nullopt) {
    ui::Graph graph;
    graph.series.push_back({values.values(), color, name});
    graph.samples = kHistory;
    graph.maximum = maximum;
    graph.value = std::move(reading);
    auto element = ui::graph(std::move(key), std::move(name), std::move(graph));
    element.height = ui::fixed(height);
    return element;
  }

  // A caption, a level from 0 to 1 and what it reads, as a row of a grid of figures.
  static ui::Element level(std::string key, std::string caption, float fraction, std::string value,
                           float valueWidth) {
    auto meter = ui::meter("meter", caption, fraction);
    meter.width = ui::fixed(kMeterWidth);
    auto text = ui::label("value", std::move(value), ui::LabelStyle::Tabular);
    text.width = ui::fixed(valueWidth);
    return ui::labelled(std::move(key), ui::label("caption", std::move(caption)),
                        {std::move(meter), std::move(text), ui::spacer("gap")});
  }

  // What a graph reaches at its top, under it.
  static ui::Element scale(const std::string &top) {
    return ui::label("scale", "Full scale: " + top + ".", ui::LabelStyle::Secondary);
  }
  static ui::Element scale(float topWatts) {
    return scale(number(static_cast<uint64_t>(topWatts)) + " W");
  }

  // A page that scrolls when its parts do not fit, filling the tab's page.
  static ui::Element scrolling(std::vector<ui::Element> parts) {
    auto element = ui::scroll("page", std::move(parts), 0, {.gap = 8});
    element.height = ui::fill();
    return element;
  }

  ui::Element processorPage() {
    const auto &processors = model_.processors();
    std::vector<ui::Element> parts;
    parts.push_back(
        headed("summary", "Processor use", model_.ready() ? percent(model_.busy()) : ""));
    parts.push_back(
        history("all", "Processor use", model_.busyHistory(), 140, 1, percent(model_.busy())));

    // Each processor's graph, four to a row.
    constexpr size_t kAcross = 4;
    std::vector<ui::Element> rows;
    for (size_t first = 0; first < processors.size(); first += kAcross) {
      std::vector<ui::Element> cells;
      for (size_t index = first; index < first + kAcross; ++index) {
        if (index >= processors.size()) {
          cells.push_back(ui::spacer("cell" + number(index)));
          continue;
        }
        const auto &processor = processors[index];
        auto title = "Processor " + number(processor.number);
        auto caption = title;
        if (processor.performanceState != kNoPerformanceState) {
          caption += ", P" + number(processor.performanceState);
        }
        auto reading = ui::label("now", percent(processor.busy), ui::LabelStyle::Tabular);
        reading.width = ui::content();
        cells.push_back(ui::column(
            "cell" + number(index),
            {ui::row("caption",
                     {ui::label("name", caption, ui::LabelStyle::Secondary), std::move(reading)}),
             history("graph", title, processor.history, 80, 1, percent(processor.busy))}));
      }
      rows.push_back(ui::row("row" + number(first / kAcross), std::move(cells), {.gap = 8}));
    }
    parts.push_back(ui::column("each", std::move(rows), {.gap = 8}));

    char interrupts[32];
    std::snprintf(interrupts, sizeof(interrupts), "%.0f a second",
                  static_cast<double>(model_.interrupts()));
    parts.push_back(ui::grid(
        "figures",
        {figure("processors", "Processors", number(processors.size())),
         figure("processes", "Processes", number(model_.processes().size())),
         figure("threads", "Threads", number(model_.threadCount())),
         figure("up", "Up for", stats::text::formatDuration(model_.latest().upMicroseconds)),
         figure("interrupts", "Interrupt calls", interrupts)}));
    return scrolling(std::move(parts));
  }

  ui::Element memoryPage() {
    const auto &colors = appearance_.current().colors;
    auto summary = stats::text::summarise(model_.latest().memory);
    auto used = summary.totalBytes
                    ? static_cast<float>(summary.usedBytes) / static_cast<float>(summary.totalBytes)
                    : 0.0f;
    std::vector<ui::Element> parts;
    parts.push_back(headed("summary", "Memory in use",
                           bytes(summary.usedBytes) + " of " + bytes(summary.totalBytes)));

    ui::Graph graph;
    graph.series.push_back({model_.usedHistory().values(), std::nullopt, "In use"});
    graph.series.push_back({model_.cacheHistory().values(), colors.pointedRule, "Cache"});
    graph.samples = kHistory;
    graph.stacked = true;
    graph.value = percent(used) + " in use";
    auto drawn = ui::graph("graph", "Memory in use", std::move(graph));
    drawn.height = ui::fixed(140);
    parts.push_back(std::move(drawn));

    // What the two shades are, as a legend: a swatch before each name, the second 16 units after
    // the first's.
    auto swatch = [](std::string key, std::string name, uint32_t color) {
      auto made = ui::meter(std::move(key), std::move(name), 1, color);
      made.width = ui::fixed(18);
      return made;
    };
    auto named = [](std::string key, std::string text) {
      auto made = ui::label(std::move(key), std::move(text));
      made.width = ui::content();
      return made;
    };
    auto between = ui::spacer("between");
    between.width = ui::fixed(12);
    parts.push_back(ui::row(
        "legend", {swatch("used", "In use", colors.selection),
                   named("usedName", "In use " + bytes(summary.usedBytes)), std::move(between),
                   swatch("cache", "Cache", colors.pointedRule),
                   named("cacheName", "Cache " + bytes(summary.cachedBytes)), ui::spacer("gap")}));

    const auto &memory = model_.latest().memory;
    std::vector<ui::Element> rows = {
        figure("total", "Total", bytes(summary.totalBytes)),
        level("used", "In use", used, percent(used), 48),
        figure("free", "Free", bytes(summary.freeBytes)),
        figure("cache", "Cache", bytes(summary.cachedBytes)),
        figure("lazy", "Lazily freed", bytes(summary.lazyBytes)),
        figure("kernel", "Kernel", bytes(summary.kernelBytes)),
        figure("heap", "Kernel heap",
               bytes(summary.heapBytes) + ", " + bytes(summary.heapInUseBytes) + " allocated"),
        figure("stacks", "Kernel stacks", bytes(summary.stackBytes)),
        figure("tables", "Page tables", bytes(summary.tableBytes)),
        figure("devices", "Device tables", bytes(summary.deviceBytes)),
        figure("reserved", "Reserved at boot", bytes(summary.reservedBytes)),
        figure("compressed", "Compressed",
               summary.compressedBytes
                   ? bytes(summary.compressedBytes) + " held in " + bytes(summary.storeBytes)
                   : "None"),
        figure("pressure", "Pressure",
               memory.pressure == stats::Pressure::kNormal    ? "Normal"
               : memory.pressure == stats::Pressure::kWarning ? "Warning"
                                                              : "Critical"),
        figure("reclaims", "Faults reclaiming cache", number(memory.faultReclaims)),
        figure("decompressions", "Pages decompressed", number(memory.decompressions)),
    };
    parts.push_back(ui::grid("figures", std::move(rows)));
    return scrolling(std::move(parts));
  }

  ui::Element gpuPage() {
    const auto &gpus = model_.gpus();
    std::vector<ui::Element> parts;
    if (gpus.empty()) {
      parts.push_back(ui::paragraph("none", "This computer has no GPU that programs use."));
      return scrolling(std::move(parts));
    }
    for (size_t index = 0; index < gpus.size(); ++index) {
      const auto &use = gpus[index];
      const auto &gpu = use.gpu;
      auto title = gpu.device.empty() ? gpu.name : gpu.device + " (" + gpu.name + ")";
      std::vector<ui::Element> section;
      if (!gpu.reports) {
        section.push_back(ui::label("heading", title, ui::LabelStyle::Heading));
        section.push_back(
            ui::paragraph("silent", "Its driver, " + gpu.driver + ", does not report use."));
        parts.push_back(ui::column("gpu" + number(index), std::move(section)));
        continue;
      }
      auto busy = use.busy ? percent(*use.busy) : std::string();
      section.push_back(headed("summary", title, busy));
      section.push_back(history("graph", "GPU use", use.history, 140, 1, busy));

      std::vector<ui::Element> rows = {
          figure("graphics", "Graphics clock",
                 gpu.graphicsClock ? number(gpu.graphicsClock) + " MHz" : "Unknown"),
          figure("fabric", "Fabric clock",
                 gpu.fabricClock ? number(gpu.fabricClock) + " MHz" : "Unknown"),
          figure("engine", "Graphics engine", gpu.graphicsOn ? "On" : "Off, to save power"),
      };
      for (size_t at = 0; at < use.rings.size(); ++at) {
        const auto &ring = use.rings[at];
        rows.push_back(level("ring" + number(at), capitalized(ring.name), ring.busy,
                             percent(ring.busy) +
                                 (ring.pending ? ", " + number(ring.pending) + " queued" : ""),
                             120));
      }
      // The programs whose work it ran, busiest first, in a grid whose captions line up with the
      // figures'.
      constexpr size_t kProgramsShown = 8;
      auto shown = std::min(use.programs.size(), kProgramsShown);
      std::vector<std::string> captions;
      for (size_t at = 0; at < shown; ++at) {
        captions.push_back(use.programs[at].name);
      }
      section.push_back(ui::grid("figures", std::move(rows), {}, captions));
      if (shown) {
        section.push_back(ui::label("programsHeading", "Programs", ui::LabelStyle::Heading));
        std::vector<ui::Element> programs;
        std::vector<std::string> figures = {"Graphics clock", "Fabric clock", "Graphics engine"};
        for (const auto &ring : use.rings) {
          figures.push_back(capitalized(ring.name));
        }
        for (size_t at = 0; at < shown; ++at) {
          const auto &program = use.programs[at];
          programs.push_back(figure("program" + number(at), program.name,
                                    percent(program.share) + ", " +
                                        stats::text::formatDuration(program.microseconds) + " in " +
                                        number(program.submissions) + " submissions"));
        }
        section.push_back(ui::grid("programs", std::move(programs), {}, figures));
      }
      parts.push_back(ui::column("gpu" + number(index), std::move(section), {.gap = 8}));
    }
    return scrolling(std::move(parts));
  }

  // What the processor says of its package's limits and idle states, where it does.
  void packageFigures(std::vector<ui::Element> &rows) const {
    const auto &package = model_.latest().package;
    if (!package.available) {
      return;
    }
    const auto &info = package.info;
    const auto &use = model_.packageUse();
    if (info.known & kPackageLimitReasons) {
      auto named = [](uint32_t limits) {
        return limits ? capitalized(stats::limitNames(limits)) : std::string("Nothing");
      };
      rows.push_back(figure("limited", "Speed limited by", named(info.limitedBy)));
      rows.push_back(figure("everLimited", "Limited since power on by", named(info.wasLimitedBy)));
    }
    if (info.known & kPackageThrottledTime) {
      auto since = stats::text::formatDuration(info.throttledMicroseconds) + " since power on";
      rows.push_back(figure("heldBack", "Held back by power limits",
                            use && use->heldBack ? percent(*use->heldBack) + ", " + since : since));
    }
    if (info.baseMilliwatts) {
      rows.push_back(
          figure("base", "Rated power", watts(static_cast<float>(info.baseMilliwatts) / 1000)));
    }
    for (auto [key, caption, limit] :
         {std::tuple{"sustained", "Sustained limit", info.sustained},
          std::tuple{"burst", "Burst limit", info.burst},
          std::tuple{"peak", "Peak limit", SystemPowerLimit{info.peakMilliwatts, 0}},
          std::tuple{"platformSustained", "Whole machine's sustained limit",
                     info.platformSustained},
          std::tuple{"platformBurst", "Whole machine's burst limit", info.platformBurst}}) {
      if (limit.milliwatts) {
        rows.push_back(figure(key, caption, powerLimit(limit)));
      }
    }
    if (use) {
      for (const auto &idle : use->idleStates) {
        auto name = "C" + number(idle.state);
        rows.push_back(
            level("idle" + name, "Package idle in " + name, idle.share, percent(idle.share), 48));
      }
    }
  }

  ui::Element powerPage() {
    std::vector<ui::Element> sections;
    const auto &batteries = model_.batteries();
    const auto &status = model_.latest().power;

    for (size_t index = 0; index < batteries.size(); ++index) {
      const auto &use = batteries[index];
      const auto &battery = use.battery;
      auto known = battery.percent != 255;
      auto title = batteries.size() > 1 ? "Battery " + number(index + 1) : std::string("Battery");
      if (!battery.model.empty()) {
        title += " (" + battery.model + ")";
      }
      std::vector<ui::Element> section;
      section.push_back(headed("summary", title, known ? number(battery.percent) + "%" : ""));

      std::string state = battery.charging             ? "Charging"
                          : battery.discharging        ? "Discharging"
                          : status && status->acOnline ? "Plugged in, not charging"
                                                       : "Idle";
      if (use.watts && (battery.charging || battery.discharging)) {
        state += " at " + watts(*use.watts);
      }
      if (battery.seconds && (battery.charging || battery.discharging)) {
        state += ", " + remaining(battery.seconds) + (battery.charging ? " to full" : " left");
      }
      if (battery.critical) {
        state += ", critically low";
      }
      std::vector<ui::Element> rows;
      std::string charge = known ? number(battery.percent) + "%" : "No reading";
      if (auto left = wattHours(battery, battery.remaining); known && left) {
        char text[24];
        std::snprintf(text, sizeof(text), ", %.1f Wh", static_cast<double>(*left));
        charge += text;
      }
      rows.push_back(level("charge", "Charge",
                           known ? static_cast<float>(battery.percent) / 100 : 0, charge, 100));
      rows.push_back(figure("state", "State", state));
      auto full = wattHours(battery, battery.lastFull);
      auto design = wattHours(battery, battery.designCapacity);
      if (full && design && *design > 0) {
        char text[96];
        std::snprintf(text, sizeof(text), "%.1f Wh, %.0f%% of its %.1f Wh design capacity",
                      static_cast<double>(*full), static_cast<double>(*full / *design * 100),
                      static_cast<double>(*design));
        rows.push_back(figure("capacity", "Holds", text));
      }
      if (battery.cycles) {
        rows.push_back(figure("cycles", "Charge cycles", number(battery.cycles)));
      }
      if (battery.voltage) {
        char text[24];
        std::snprintf(text, sizeof(text), "%.2f V", battery.voltage / 1000.0);
        rows.push_back(figure("voltage", "Voltage", text));
      }
      section.push_back(ui::grid("figures", std::move(rows)));
      if (index == 0) {
        auto top = wattsCeiling(model_.batteryHistory().highest());
        section.push_back(history("graph", "Battery rate", model_.batteryHistory(), 100, top,
                                  use.watts ? watts(*use.watts) : ""));
        section.push_back(scale(top));
      }
      sections.push_back(ui::column("battery" + number(index), std::move(section), {.gap = 8}));
    }
    if (status && status->acPresent) {
      sections.push_back(
          ui::grid("mains", {figure("adapter", "Power adapter",
                                    status->acOnline ? "Plugged in" : "Not plugged in")}));
    }

    auto package = model_.packageWatts();
    if (package || model_.latest().package.available) {
      std::vector<ui::Element> section;
      section.push_back(
          headed("summary", "Processor package", package ? watts(*package) : std::string()));
      if (package) {
        auto top = wattsCeiling(model_.packageHistory().highest());
        section.push_back(history("graph", "Processor package", model_.packageHistory(), 100, top,
                                  watts(*package)));
        section.push_back(scale(top));
      }
      std::vector<ui::Element> rows;
      const auto &parts = model_.partWatts();
      for (auto [key, caption, drawn] : {std::tuple{"allCores", "All cores", parts.cores},
                                         std::tuple{"graphics", "Graphics", parts.graphics},
                                         std::tuple{"memory", "Memory", parts.memory},
                                         std::tuple{"platform", "Whole machine", parts.platform}}) {
        if (drawn) {
          rows.push_back(figure(key, caption, watts(*drawn)));
        }
      }
      const auto &cores = model_.coreWatts();
      const auto &energy = model_.latest().energy;
      for (size_t index = 0; index < cores.size(); ++index) {
        auto processor = index < energy.cores.size() ? energy.cores[index].processor : 0;
        rows.push_back(figure("core" + number(index), "Core " + number(index),
                              watts(cores[index]) + ", processors from " + number(processor)));
      }
      packageFigures(rows);
      if (!rows.empty()) {
        section.push_back(ui::grid("figures", std::move(rows)));
      }
      if (package) {
        section.push_back(ui::paragraph(
            "covers",
            "The package is the processor only, not the display, memory, storage or radios.",
            ui::LabelStyle::Secondary));
      }
      sections.push_back(ui::column("package", std::move(section), {.gap = 8}));
    }

    if (sections.empty()) {
      sections.push_back(ui::paragraph(
          "none", model_.ready() ? "This computer reports no power figures: it has no battery, and "
                                   "its processor does not report energy use."
                                 : ""));
    }
    return scrolling(std::move(sections));
  }

  // ---- Sensors ----

  // A row of the Sensors page: a device, or beneath it a sensor, and whether that has a graph.
  struct SensorRow {
    ui::TableRow shown;
    std::string device;
    bool sensor = false;
    bool graphed = false;
  };

  static std::string identityOf(const SensorDeviceUse &device, const SensorUse &sensor) {
    return device.name + "/" + sensor.reading.name;
  }

  // The rows the Sensors page shows, in the order the devices and their drivers give them. The
  // selection stays on the row it was on.
  void arrangeSensors() {
    sensorRows_.clear();
    if (!model_.sensors()) {
      return;
    }
    for (const auto &device : *model_.sensors()) {
      auto closed = closedDevices_.contains(device.name);
      SensorRow heading;
      heading.device = device.name;
      heading.shown.identity = device.name;
      heading.shown.cells = {device.device, "", "", "", "", ""};
      heading.shown.disclosure = closed ? ui::Disclosure::Closed : ui::Disclosure::Open;
      sensorRows_.push_back(std::move(heading));
      if (closed) {
        continue;
      }
      for (const auto &sensor : device.sensors) {
        const auto &reading = sensor.reading;
        auto kind = reading.kind;
        auto limit = [&](const std::optional<int64_t> &value) {
          return value ? measured(kind, *value) : std::string();
        };
        SensorRow row;
        row.device = device.name;
        row.sensor = true;
        row.graphed = varies(kind);
        row.shown.identity = identityOf(device, sensor);
        row.shown.depth = 1;
        // Words go after the name, which has the room for them.
        auto words = kind == stats::SensorKind::kState;
        row.shown.cells = {words ? reading.name + ": " + reading.text : reading.name,
                           measured(kind, reading.value),
                           varies(kind) ? measured(kind, sensor.lowest) : std::string(),
                           varies(kind) ? measured(kind, sensor.highest) : std::string(),
                           limit(reading.high),
                           limit(reading.critical)};
        sensorRows_.push_back(std::move(row));
      }
    }
    std::optional<size_t> selected;
    for (size_t index = 0; index < sensorRows_.size(); ++index) {
      if (sensorRows_[index].shown.identity == selectedSensor_) {
        selected = index;
      }
    }
    sensorSelected_.set(selected);
  }

  // The selection, by what the row is, and the graph, which follows it to a sensor that has one.
  void rememberSensor() {
    selectedSensor_.clear();
    if (auto index = sensorSelected_.get(); index && *index < sensorRows_.size()) {
      const auto &row = sensorRows_[*index];
      selectedSensor_ = row.shown.identity;
      if (row.graphed) {
        graphedSensor_ = row.shown.identity;
      }
    }
    host.invalidate();
  }

  // The graph of the last sensor selected that has one, or of the first that does, so that it stays
  // while other rows are selected or its own is hidden; under the sensor's name and what it reads.
  // Its top is 100 degrees, or more for a sensor hotter than that, and for a fan its top speed, or
  // the next thousand above its fastest.
  void sensorGraph(std::vector<ui::Element> &parts) const {
    const SensorDeviceUse *device = nullptr;
    const SensorUse *sensor = nullptr;
    for (const auto &each : *model_.sensors()) {
      for (const auto &candidate : each.sensors) {
        if (varies(candidate.reading.kind) &&
            (!sensor || identityOf(each, candidate) == graphedSensor_)) {
          device = &each;
          sensor = &candidate;
        }
      }
    }
    if (!sensor) {
      return;
    }

    auto kind = sensor->reading.kind;
    auto title = device->device + ", " + sensor->reading.name;
    auto now = measured(kind, sensor->reading.value);
    auto most = sensor->history.highest();
    auto heat = kind == stats::SensorKind::kTemperature;
    auto top = heat ? std::max(100.0f, std::ceil(most / 50.0f) * 50.0f)
                    : std::max({1000.0f, static_cast<float>(sensor->reading.high.value_or(0)),
                                std::ceil(most / 1000.0f) * 1000.0f});
    parts.push_back(headed("summary", title, now));
    parts.push_back(history("graph", title, sensor->history, 100, top, now));
    parts.push_back(scale(measured(kind, static_cast<int64_t>(top) * (heat ? 1000 : 1))));
  }

  ui::Element sensorsPage() {
    if (model_.sensors() && model_.sensors()->empty()) {
      return scrolling({ui::paragraph(
          "none", "This computer reports no temperatures, fan speeds or other sensors.")});
    }
    std::vector<ui::Element> parts;
    if (model_.sensors()) {
      sensorGraph(parts);
    }

    ui::Table table;
    table.columns = {
        {"name", "Sensor", ui::fill()},
        {"now", "Now", ui::fixed(96), true, true},
        {"lowest", "Lowest", ui::fixed(72), true, true},
        {"highest", "Highest", ui::fixed(72), true, true},
        {"limit", "Limit", ui::fixed(72), true, true},
        {"critical", "Critical", ui::fixed(72), true, true},
    };
    table.count = sensorRows_.size();
    table.row = [this](size_t index) {
      return index < sensorRows_.size() ? sensorRows_[index].shown : ui::TableRow{};
    };
    table.selected = sensorSelected_.bind();
    table.widths = sensorWidths_.bind();
    table.contents = "sensors";
    table.outline = true;
    table.disclose = [this](size_t index, bool open) {
      if (index >= sensorRows_.size() || sensorRows_[index].sensor) {
        return;
      }
      if (open) {
        closedDevices_.erase(sensorRows_[index].device);
      } else {
        closedDevices_.insert(sensorRows_[index].device);
      }
      arrangeSensors();
      host.invalidate();
    };
    table.selectionChanged = {lifetime_.token(), [this] { rememberSensor(); }};
    auto element = ui::table("sensors", std::move(table));
    element.height = ui::fill();
    parts.push_back(std::move(element));
    auto page = ui::column("page", std::move(parts), {.gap = 8});
    page.height = ui::fill();
    return page;
  }

  ui::Element pageFor(const std::string &page) {
    if (page == "processor") {
      return processorPage();
    }
    if (page == "memory") {
      return memoryPage();
    }
    if (page == "gpu") {
      return gpuPage();
    }
    if (page == "power") {
      return powerPage();
    }
    if (page == "sensors") {
      return sensorsPage();
    }
    return processesPage();
  }

  ui::Element view() {
    auto page = page_.get();
    host.setRestore({.id = "activity", .url = std::string(kScheme) + page});
    auto tabs = ui::tabs("tabs", kPages, page_.bind(), pageFor(page),
                         {lifetime_.token(), [this] { turned(); }});
    tabs.height = ui::fill();
    tabs.label = "Pages";
    auto body = ui::column("body", {std::move(tabs)}, {.inset = 8});
    body.height = ui::fill();

    auto summary = stats::text::summarise(model_.latest().memory);
    auto memory = summary.totalBytes ? static_cast<float>(summary.usedBytes) /
                                           static_cast<float>(summary.totalBytes)
                                     : 0.0f;
    std::vector<ui::Element> cells;
    auto counts = ui::label("counts", number(model_.processes().size()) + " processes, " +
                                          number(model_.threadCount()) + " threads");
    counts.width = ui::fixed(180);
    cells.push_back(std::move(counts));
    auto processors = ui::label(
        "processors", "Processors " + (model_.ready() ? percent(model_.busy()) : std::string()));
    processors.width = ui::fixed(120);
    cells.push_back(std::move(processors));
    auto used = ui::label("memory", "Memory " + percent(memory));
    if (!model_.batteries().empty() && model_.batteries().front().battery.percent != 255) {
      used.width = ui::fixed(110);
      cells.push_back(std::move(used));
      cells.push_back(ui::label(
          "battery", "Battery " + number(model_.batteries().front().battery.percent) + "%"));
    } else {
      cells.push_back(std::move(used));
    }
    auto root = ui::column("window", {std::move(body), ui::statusBar("status", std::move(cells))},
                           {.gap = 0});
    root.width = ui::fill();
    root.height = ui::fill();
    endingDialogs(root);
    return root;
  }

  // ---- Commands ----

  // The window's commands: a page each, the next and previous pages, ending the selected process,
  // how often to read, in a submenu, and the settings. See apps/activity/README.md#commands.
  std::vector<ui::Command> commands() {
    std::vector<ui::Command> commands;
    auto shown = page_.get();
    for (size_t index = 0; index < kPages.size(); ++index) {
      const auto &page = kPages[index];
      commands.push_back(
          {.id = "page-" + page.key,
           .title = page.title,
           .keywords = {"page", "tab", "show"},
           .chord = ui::Chord::parse("Ctrl+" + number(index + 1)).value_or(ui::Chord()),
           .checked = shown == page.key,
           .radio = true,
           .run = [this, key = page.key] { show(key); }});
    }
    commands.push_back({.id = "next-page",
                        .title = "Next Page",
                        .separated = true,
                        .keywords = {"tab"},
                        .chord = ui::Chord::parse("Ctrl+Tab").value_or(ui::Chord()),
                        .run = [this] { step(1); }});
    commands.push_back({.id = "previous-page",
                        .title = "Previous Page",
                        .keywords = {"tab"},
                        .chord = ui::Chord::parse("Ctrl+Shift+Tab").value_or(ui::Chord()),
                        .run = [this] { step(-1); }});
    auto endable = chosen().has_value();
    commands.push_back({.id = "end-process",
                        .title = "End Process\u2026",
                        .separated = true,
                        .keywords = {"kill", "quit", "terminate", "stop", "task"},
                        .chord = ui::Chord::parse("Delete").value_or(ui::Chord()),
                        .enabled = endable,
                        .run = [this] { confirmEnd(false); }});
    commands.push_back({.id = "force-end-process",
                        .title = "Force End Process\u2026",
                        .keywords = {"kill", "force quit", "terminate", "task"},
                        .chord = ui::Chord::parse("Shift+Delete").value_or(ui::Chord()),
                        .enabled = endable,
                        .run = [this] { confirmEnd(true); }});
    struct Speed {
      const char *id;
      const char *title;
      double seconds;
    };
    constexpr Speed kSpeeds[] = {{"update-half-second", "Every Half Second", 0.5},
                                 {"update-second", "Every Second", 1},
                                 {"update-two-seconds", "Every 2 Seconds", 2},
                                 {"update-five-seconds", "Every 5 Seconds", 5}};
    auto now = interval();
    for (const auto &speed : kSpeeds) {
      commands.push_back(
          {.id = speed.id,
           .title = speed.title,
           .menu = "Update Speed",
           .separated = &speed == kSpeeds,
           .keywords = {"update speed", "interval", "refresh"},
           .enabled = settings_ != nullptr,
           .checked = std::fabs(now - speed.seconds) < 0.01,
           .radio = true,
           .run = [this, seconds = speed.seconds] { save("interval", settings::Value(seconds)); }});
    }
    commands.push_back({.id = "meters",
                        .title = "Meters on the Bar\u2026",
                        .separated = true,
                        .keywords = {"bar", "panel", "graph", "processor", "memory", "gpu"},
                        .run = [this] { executor_.spawn(openUrl("settings:system.meters")); }});
    commands.push_back({.id = "settings",
                        .title = "Settings",
                        .keywords = {"preferences"},
                        .chord = ui::Chord::request(','),
                        .run = [this] { showSettings(); }});
    commands.push_back({.id = "close",
                        .title = "Close",
                        .chord = ui::Chord::parse("Super+W").value_or(ui::Chord()),
                        .run = [this] { stop(); }});
    return commands;
  }

  void show(const std::string &page) {
    page_.set(page);
    turned();
    host.invalidate();
  }

  // After the page changes: the commands say which is shown, and a reading is taken at once, since
  // some pages ask for what the others do not.
  void turned() {
    commands_.refresh();
    soon();
  }
  void step(int by) {
    auto page = page_.get();
    size_t at = 0;
    for (size_t index = 0; index < kPages.size(); ++index) {
      if (kPages[index].key == page) {
        at = index;
      }
    }
    auto count = static_cast<int>(kPages.size());
    show(kPages[static_cast<size_t>((static_cast<int>(at) + by + count) % count)].key);
  }

  // Keeps a setting, which the watcher then brings to this window.
  void save(const char *key, settings::Value value) {
    if (!settings_) {
      return;
    }
    settings::Diagnostic error;
    if (!settings_->set(key, std::move(value), error) || !settings_->save(error)) {
      base::logError("The setting %s was not saved: %s", key, error.format().c_str());
      return;
    }
    commands_.refresh();
    soon();
  }

  // Activity --settings, in a process of its own, so it stays open when this window closes.
  // Opens a URL as plumbing would, as the bar's meters are chosen in Settings at
  // settings:system.meters.
  base::Task openUrl(std::string url) {
    Work held(*this);
    auto opened = co_await base::openService(executor_, "open");
    if (!opened.ok()) {
      base::logError("The Open service is unavailable (%ld).", static_cast<long>(opened.status()));
      co_return;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client broker(transport);
    transport.start();
    auto request = broker.urlRequest();
    request.setUrl(url.c_str());
    auto answer = co_await request.send();
    transport.stop();
    if (!answer.ok()) {
      base::logError("Could not open %s (%ld).", url.c_str(), static_cast<long>(answer.status()));
    }
  }

  void showSettings() {
    const char *self = *base::programPath() ? base::programPath() : "Activity";
    const char *arguments[] = {"Activity", "--settings"};
    base::SpawnRequest request;
    request.name = self;
    request.arguments = arguments;
    request.argumentCount = 2;
    uint64_t id = 0;
    if (base::spawn(request, &id) != 0) {
      base::logError("Activity's settings window could not be opened.");
    }
  }

  void stopIfIdle() {
    if (!running_ && drained()) {
      executor_.stop();
    }
  }
  void fail(const char *message) {
    base::logError("%s", message);
    result = 1;
    stop();
  }

  base::Executor &executor_;
  bool smoke_ = false;
  bool smoked_ = false;
  bool running_ = true;
  unsigned work_ = 0;
  ui::Lifetime lifetime_;
  // What the host draws with, declared before it so they outlive it.
  ui::AppearanceSettings appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();
  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> watcher_;
  ui::Commands commands_;

  Model model_;
  Reader reader_;
  base::Timer timer_;
  // Whether to take the next reading as soon as this one is done.
  bool hurried_ = false;

  ui::State<std::string> page_{std::string()};
  std::vector<Row> rows_;
  std::set<uint64_t> expanded_;
  ui::State<std::optional<size_t>> selected_{std::optional<size_t>()};
  std::string selectedIdentity_;
  ui::State<ui::TableSort> sort_{ui::TableSort{"cpu", true}};
  ui::State<ui::TableWidths> widths_{ui::TableWidths()};

  // The Sensors page's rows, made again with each reading; the devices whose sensors are hidden;
  // and the row selected and the sensor graphed, by what they are.
  std::vector<SensorRow> sensorRows_;
  std::set<std::string> closedDevices_;
  ui::State<std::optional<size_t>> sensorSelected_{std::optional<size_t>()};
  std::string selectedSensor_;
  std::string graphedSensor_;
  ui::State<ui::TableWidths> sensorWidths_{ui::TableWidths()};

  // The process ending asks about, while its question is shown, and why the last end was refused,
  // until dismissed.
  struct Ending {
    Chosen process;
    bool force = false;
  };
  std::optional<Ending> ending_;
  std::optional<std::string> refusal_;

public:
  ui::WindowHost host;

private:
  ui::launcher::ApplicationMenu menu_;
};

// Activity --settings [--smoke]: Activity's settings window, a form over its own domain.
int settingsWindow(bool smoke) {
  settings::Diagnostic error;
  auto store = settings::domain::openApplication(error);
  if (!store) {
    base::logError("Activity's settings could not be read: %s.", error.format().c_str());
    return 1;
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  settings::Registry registry;
  registry.adopt("apps.activity", std::move(store));
  settings::FormWindow window(executor, std::move(registry),
                              {.name = "Activity Settings", .smoke = smoke});
  executor.spawn(window.start());
  executor.run();
  window.stop();
  executor.drain();
  window.close();
  return window.result;
}
} // namespace

// Activity [--smoke] [page] | Activity --settings [--smoke]
int run(int argc, char **argv) {
  if (argc > 1 && std::strcmp(argv[1], "--settings") == 0) {
    return settingsWindow(argc > 2 && std::strcmp(argv[2], "--smoke") == 0);
  }
  bool smoke = false;
  std::string page;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else if (page.empty() && argv[i][0] != '-' &&
               !pageOf(std::string(kScheme) + argv[i]).empty()) {
      page = argv[i];
    } else {
      std::fprintf(stderr, "Usage: Activity [--smoke] [processes|processor|memory|gpu|power]\n"
                           "       Activity --settings [--smoke]\n");
      return 1;
    }
  }

  // An opening naming a page shows it, in the instance already running if there is one.
  if (smoke) {
    open::standAlone();
  } else {
    if (auto intent = open::takeIntent(); intent && page.empty()) {
      page = pageOf(intent->url);
    }
    open::Opening forwarded;
    if (!page.empty()) {
      forwarded.intent.url = std::string(kScheme) + page;
    }
    if (open::join(forwarded).delivered) {
      return 0;
    }
  }

  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  Activity application(executor, page, smoke);
  executor.spawn(application.start());
  if (!smoke) {
    open::follow(executor, [&](open::Opening opening) { application.opened(opening); });
  }
  executor.run();
  // Openings from now on start another Activity rather than reaching one that is closing.
  if (!smoke) {
    open::leave();
  }
  application.stop();
  executor.drain();
  application.close();
  if (!application.drained()) {
    base::logError("Activity did not drain pending work.");
    return 1;
  }
  return application.result;
}
} // namespace desktop::activity

int main(int argc, char **argv, char **) { return desktop::activity::run(argc, argv); }
