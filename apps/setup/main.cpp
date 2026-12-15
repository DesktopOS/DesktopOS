/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Setup
 *   Desktop Applications
 **********************************************************/
#include "disks.h"
#include "installpage.h"
#include "page.h"
#include "worker.h"

#include <base/executor.h>
#include <base/log.h>
#include <cstdio>
#include <cstring>
#include <open/instance.h>
#include <open/intent.h>
#include <optional>
#include <string>
#include <ui/appearance.h>
#include <ui/host.h>
#include <ui/launcher/menu.h>
#include <utility>
#include <vector>

// Setup: installs a build on a disk, and shows the machine's disks and what can be done to them, in
// a window. See apps/setup/README.md.
namespace desktop::setup::app {

namespace {

constexpr const char *kInstallTab = "install";
constexpr const char *kDisksTab = "disks";

class Setup : public Frame {
  // Counts a coroutine of this application's, so stopping waits for it.
  struct Work {
    Setup &owner;
    explicit Work(Setup &owner) : owner(owner) { ++owner.work_; }
    ~Work() {
      --owner.work_;
      owner.stopIfIdle();
    }
  };

public:
  Setup(base::Executor &executor, bool smoke)
      : executor_(executor), smoke_(smoke),
        worker_(executor, {.surveyed = [this](Found found) { surveyed(std::move(found)); },
                           .progress = [this](Progress progress) { advanced(std::move(progress)); },
                           .failed = [this](std::string why) { unreachable(std::move(why)); }}),
        install_(*this), disks_(*this), host(
                                            executor, [this] { return view(); }, fonts_, pictures_,
                                            appearance_.current().colors, hostOptions()),
        menu_(executor, host.window(), commands_, appearance_.current(),
              {.program = "Setup", .idle = [this] { stopIfIdle(); }}) {
    commands_.declare([this] { return commands(); });
  }

  int result = 0;

  base::Task start() {
    Work held(*this);
    auto opened = co_await host.window().open("Setup");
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
    if (!host.start()) {
      co_return;
    }
    if (!worker_.start()) {
      fail("Could not start the thread that works on disks.");
    }
  }

  void opened() { executor_.spawn(activating()); }

  void stop() {
    if (!std::exchange(running_, false)) {
      return;
    }
    lifetime_.cancel();
    worker_.stop();
    menu_.stop();
    host.stop();
    stopIfIdle();
  }
  void close() { host.close(); }
  bool drained() const { return (work_ == 0) && host.idle() && menu_.idle(); }

  // ---- For the pages ----

  void perform(std::string doing, Worker::Operation operation,
               std::function<void(const Outcome &)> then) override {
    if (!running_ || busy()) {
      return;
    }
    doing_ = std::move(doing);
    progress_ = {};
    executor_.spawn(performing(std::move(operation), std::move(then)));
    changed();
  }
  bool busy() const override { return !doing_.empty(); }
  void changed() override {
    commands_.refresh();
    host.invalidate();
  }
  std::weak_ptr<bool> lifetime() const override { return lifetime_.token(); }
  ui::Fonts &fonts() override { return fonts_; }

private:
  ui::WindowHost::Options hostOptions() {
    ui::WindowHost::Options options;
    options.name = "Setup";
    options.padding = 0;
    options.tooltips = true;
    options.intercept = [this](const window::Event &event) {
      if (menu_.accept(event)) {
        return true;
      }
      // What an operation has begun on a disk is finished first.
      if ((event.kind == window::Input::kClose) && busy()) {
        refuseClose();
        return true;
      }
      return false;
    };
    options.commands = &commands_;
    options.ended = [this](ui::WindowHost::End end) {
      if (end != ui::WindowHost::End::Closed) {
        result = 1;
      }
      stop();
    };
    options.idle = [this] { stopIfIdle(); };
    options.presented = [this] {
      // A smoke run ends once it has drawn what the disks hold.
      if (smoke_ && found_) {
        stop();
      }
    };
    return options;
  }

  base::Task activating() {
    Work held(*this);
    if (running_) {
      (void)co_await host.window().activate();
    }
  }

  base::Task performing(Worker::Operation operation, std::function<void(const Outcome &)> then) {
    Work held(*this);
    auto outcome = co_await worker_.perform(std::move(operation));
    auto did = std::exchange(doing_, {});
    refused_ = false;
    if (!running_ || !outcome) {
      co_return;
    }
    if (then) {
      then(*outcome);
    }
    if (!outcome->told.recovery.empty()) {
      notices_.push_back({"Recovery Key",
                          "Write this key down. It unlocks the volume if you lose its password, "
                          "and is not stored anywhere:",
                          outcome->told.recovery});
    }
    if (!outcome->told.note.empty()) {
      notices_.push_back({"Setup", outcome->told.note, ""});
    }
    if (!outcome->okay) {
      std::string why;
      for (const auto &problem : outcome->problems) {
        base::logWarning("%s: %s.", did.c_str(), problem.c_str());
        why += (why.empty() ? "" : " ") + sentence(problem);
      }
      notices_.push_back({"Setup", did + " failed. " + why, ""});
    }
    changed();
  }

  void surveyed(Found found) {
    found_ = std::move(found);
    install_.surveyed(found_);
    disks_.surveyed(found_);
    changed();
  }
  void advanced(Progress progress) {
    progress_ = std::move(progress);
    host.invalidate();
  }
  void unreachable(std::string why) {
    notices_.push_back({"Setup", sentence(std::move(why)), ""});
    changed();
    if (smoke_) {
      fail("The disks could not be reached.");
    }
  }
  void turn(const char *page) {
    page_.set(page);
    changed();
  }
  void refuseClose() {
    refused_ = true;
    host.invalidate();
  }

  // ---- The window ----

  ui::Element view() {
    auto shown = page_.get() == kDisksTab;
    auto tabs = ui::tabs("tabs", {{kInstallTab, "Install"}, {kDisksTab, "Disks"}}, page_.bind(),
                         shown ? disks_.view() : install_.view());
    tabs.height = ui::fill();
    tabs.label = "Pages";
    auto body = ui::column("body", {std::move(tabs)}, {.inset = 8});
    body.height = ui::fill();

    std::vector<ui::Element> cells;
    cells.push_back(ui::label("status", statusText()));
    if (busy() && progress_.total) {
      auto meter =
          ui::meter("progress", "Progress",
                    static_cast<float>(progress_.done) / static_cast<float>(progress_.total));
      meter.width = ui::fixed(160);
      cells.push_back(std::move(meter));
    }
    auto root = ui::column("window", {std::move(body), ui::statusBar("status", std::move(cells))},
                           {.gap = 0});
    root.width = ui::fill();
    root.height = ui::fill();
    if (shown) {
      disks_.dialogs(root);
    } else {
      install_.dialogs(root);
    }
    noticeDialog(root);
    return root;
  }

  std::string statusText() const {
    if (!busy()) {
      return found_ ? std::string() : "Reading the disks\u2026";
    }
    if (!progress_.total) {
      return doing_ + "\u2026";
    }
    const char *stage = (progress_.stage == Stage::kFetching)   ? "fetching "
                        : (progress_.stage == Stage::kChecking) ? "checking "
                                                                : "writing ";
    return doing_ + ": " + stage + progress_.name;
  }

  // The first of what there is to say, until it is dismissed, or else why the window did not close,
  // until it can.
  void noticeDialog(ui::Element &root) {
    if (notices_.empty() && !refused_) {
      return;
    }
    auto refusal = notices_.empty();
    auto notice =
        refusal ? Notice{"Setup",
                         doing_ + " is still running. Setup can be closed when it finishes.", ""}
                : notices_.front();
    auto dismiss = ui::Action{lifetime_.token(), [this, refusal] {
                                if (refusal) {
                                  refused_ = false;
                                } else {
                                  notices_.erase(notices_.begin());
                                }
                                host.invalidate();
                              }};
    Sheet sheet(fonts_, 420);
    sheet.say(notice.text);
    if (!notice.key.empty()) {
      sheet.say(notice.key, ui::LabelStyle::Heading);
    }
    sheet.answer({ui::defaultButton("ok", "OK", dismiss)});
    root.popups.push_back(sheet.dialog("notice", notice.title, dismiss));
  }

  std::vector<ui::Command> commands() {
    std::vector<ui::Command> commands;
    if (page_.get() == kDisksTab) {
      disks_.addCommands(commands);
    } else {
      install_.addCommands(commands);
    }
    commands.push_back({.id = "page-install",
                        .title = "Show Install",
                        .separated = true,
                        .keywords = {"tab", "page"},
                        .enabled = page_.get() != kInstallTab,
                        .run = [this] { turn(kInstallTab); }});
    commands.push_back({.id = "page-disks",
                        .title = "Show Disks",
                        .keywords = {"tab", "page", "partitions"},
                        .enabled = page_.get() != kDisksTab,
                        .run = [this] { turn(kDisksTab); }});
    commands.push_back({.id = "refresh",
                        .title = "Refresh",
                        .separated = true,
                        .keywords = {"reload", "rescan"},
                        .chord = ui::Chord::parse("F5").value_or(ui::Chord()),
                        .enabled = !busy(),
                        .run = [this] { worker_.refresh(); }});
    commands.push_back({.id = "close",
                        .title = "Close",
                        .chord = ui::Chord::parse("Super+W").value_or(ui::Chord()),
                        .run = [this] {
                          if (busy()) {
                            refuseClose();
                          } else {
                            stop();
                          }
                        }});
    return commands;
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

  struct Notice {
    std::string title;
    std::string text;

    // A recovery key, on a line of its own.
    std::string key;
  };

  base::Executor &executor_;
  bool smoke_ = false;
  bool running_ = true;
  unsigned work_ = 0;
  ui::Lifetime lifetime_;

  // What the host draws with, declared before it so they outlive it.
  ui::AppearanceSettings appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();
  ui::Commands commands_;

  // What the operation running is doing, or empty, and how far it has got.
  std::string doing_;
  Progress progress_;
  std::vector<Notice> notices_;

  // Whether the window was asked to close during it.
  bool refused_ = false;
  Found found_;
  Worker worker_;
  ui::State<std::string> page_{std::string(kInstallTab)};
  InstallPage install_;
  DisksPage disks_;

public:
  ui::WindowHost host;

private:
  ui::launcher::ApplicationMenu menu_;
};
} // namespace

// Setup [--smoke]
int run(int argc, char **argv) {
  auto smoke = false;
  for (int index = 1; index < argc; ++index) {
    if (std::strcmp(argv[index], "--smoke") == 0) {
      smoke = true;
    } else {
      std::fprintf(stderr, "Usage: Setup [--smoke]\n");
      return 1;
    }
  }
  if (smoke) {
    open::standAlone();
  } else if (open::join({}).delivered) {
    return 0;
  }

  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  Setup application(executor, smoke);
  executor.spawn(application.start());
  if (!smoke) {
    open::follow(executor, [&](open::Opening) { application.opened(); });
  }
  executor.run();
  // Openings from now on start another Setup rather than reaching one that is closing.
  if (!smoke) {
    open::leave();
  }
  application.stop();
  executor.drain();
  application.close();
  if (!application.drained()) {
    base::logError("Setup did not drain pending work.");
    return 1;
  }
  return application.result;
}
} // namespace desktop::setup::app

int main(int argc, char **argv, char **) { return desktop::setup::app::run(argc, argv); }
