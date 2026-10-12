#pragma once
#include "form.h"
#include <base/async.h>
#include <base/log.h>
#include <base/timer.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <ui/host.h>
#include <utility>

namespace desktop::settings {
// Owns the window and coroutine resources. Stop, drain the executor, then close.
class Application {
  struct Work {
    Application &owner;
    explicit Work(Application &owner) : owner(owner) { ++owner.work; }
    ~Work() {
      --owner.work;
      owner.stopIfIdle();
    }
  };

public:
  explicit Application(base::Executor &executor, Registry registry, bool smoke = false)
      : registry_(std::move(registry)), executor_(executor),
        host(
            executor, [this] { return form.view(); }, fonts_, pictures_, appearance_.colors,
            hostOptions()),
        smoke_(smoke) {
    form.save = [this] {
      if (!running_ || form.busy) {
        return;
      }
      form.busy = true;
      form.status = "Updating the preview...";
      host.perform([this, lifetime = form.lifetime.token()] { return apply(lifetime); });
      host.invalidate();
    };
  }
  Form form;
  int result = 0;
  unsigned work = 0;

  base::Task start(base::Channel channel = {}) {
    Work held(*this);
    auto opened = channel.valid() ? co_await host.window().attach(std::move(channel))
                                  : co_await host.window().open("Settings");
    if (!running_) {
      co_return;
    }
    if (!opened) {
      fail("Could not open Settings.");
      co_return;
    }
    loadModel();
    follow();
    styleFrom(registry_.domain("system.appearance"));
    if (!fonts_.open(appearance_)) {
      fail("Could not load the Settings font.");
      co_return;
    }
    host.start();
  }
  void stop() {
    running_ = false;
    watchers_.clear();
    form.lifetime.cancel();
    host.stop();
    timer_.close();
    stopIfIdle();
  }
  void close() { host.close(); }

private:
  ui::WindowHost::Options hostOptions() {
    ui::WindowHost::Options options;
    options.name = "Settings";
    options.ended = [this](ui::WindowHost::End end) {
      if (end != ui::WindowHost::End::Closed) {
        result = 1;
      }
      stop();
    };
    options.idle = [this] { stopIfIdle(); };
    options.presented = [this] {
      if (smoke_) {
        form.save();
        stop();
      }
    };
    return options;
  }
  void stopIfIdle() {
    if (!running_ && work == 0 && host.idle()) {
      executor_.stop();
    }
  }
  void fail(const char *message) {
    base::logError("%s", message);
    result = 1;
    stop();
  }
  // Saves the form half a second after Apply, as the preview it updates, and reports how that went.
  // The host draws the result once this finishes; stopping closes the timer, which ends it.
  base::Async<bool> apply(std::weak_ptr<bool> lifetime) {
    auto live = lifetime.lock();
    if (!running_ || !live || !*live) {
      co_return false;
    }
    timer_ = base::Timer::create();
    timer_.setAfter(std::chrono::microseconds(500000));
    auto status = co_await base::Awaitable(executor_, timer_.handle());
    timer_.close();
    if (!running_ || !*live || status != SystemCallError::kSuccess) {
      co_return false;
    }
    // Reread every file first, so a change another writer made since the watcher last checked is
    // loaded into the form rather than overwritten. A file that fails to read leaves its store
    // unchanged, and the watcher has already reported it.
    Diagnostic error;
    for (const auto &name : registry_.domains()) {
      if (auto *store = registry_.domain(name)) {
        store->reload(error);
      }
    }
    if (!form.apply(registry_, error)) {
      form.busy = false;
      form.status = "Could not save settings: " + error.format();
      co_return false;
    }
    form.busy = false;
    form.status = "Preview updated; preferences saved.";
    co_return true;
  }
  void loadModel() {
    form.build(registry_);
    form.status = form.empty() ? "No settings schemas are installed."
                               : "Loaded settings; changes are saved under /User/Settings.";
  }

  // Follows each domain's user file while the window is open, so a value changed by another
  // program, by `Settings set` or by editing the file is shown here. See Form::refresh for what
  // happens to an edit in progress.
  void follow() {
    for (const auto &name : registry_.domains()) {
      auto *store = registry_.domain(name);
      if (store == nullptr) {
        continue;
      }
      store->subscribe("", [this, name](std::string_view, const Value *, const Value *) {
        if (running_ && form.refresh(registry_, name)) {
          host.invalidate();
        }
      });
      watchers_.push_back(std::make_unique<Watcher>(
          executor_, *store, registry_.roots(), name, [this, name](const Diagnostic &error) {
            form.status = "Could not read " + name + " settings: " + error.format();
            host.invalidate();
          }));
    }
  }

  // Draws in the installed appearance and follows changes to it. The registry already holds and
  // watches the domain, so this reads that store rather than opening a second one. Without it, the
  // built-in defaults apply.
  void styleFrom(Store *store) {
    if (store == nullptr) {
      return;
    }
    appearance_ = ui::Appearance::from(*store);
    store->subscribe("", [this, store](std::string_view, const Value *, const Value *) {
      auto next = ui::Appearance::from(*store);
      if (!running_ || next == appearance_) {
        return;
      }
      appearance_ = std::move(next);
      fonts_.restyle(appearance_);
      host.invalidate();
    });
  }

  Registry registry_;
  // Declared after the registry, so they stop before the stores they reload are destroyed.
  std::vector<std::unique_ptr<Watcher>> watchers_;
  base::Executor &executor_;
  // What the host draws with, declared before it so they outlive it.
  ui::Appearance appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();

public:
  ui::WindowHost host;

private:
  base::Timer timer_;
  bool smoke_ = false, running_ = true;
};
} // namespace desktop::settings
