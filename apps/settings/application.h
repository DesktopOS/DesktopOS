#pragma once
#include "form.h"
#include <base/log.h>
#include <base/timer.h>
#include <drawing/raster.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <ui/input.h>
#include <ui/paint.h>
#include <ui/popup.h>
#include <utility>

namespace desktop::settings {
// Owns the window and coroutine resources. Stop, drain the executor, then close.
class Application {
  struct Wake {
    base::Executor &executor;
    bool pending = false;
    std::coroutine_handle<> waiter;
    bool await_ready() const { return pending; }
    void await_suspend(std::coroutine_handle<> continuation) { waiter = continuation; }
    void await_resume() { pending = false; }
    void set() {
      pending = true;
      if (waiter) {
        executor.ready(std::exchange(waiter, {}));
      }
    }
  };
  struct Work {
    Application &owner;
    explicit Work(Application &owner) : owner(owner) { ++owner.work; }
    ~Work() {
      if (--owner.work == 0 && !owner.running_ && owner.popup_.idle()) {
        owner.executor_.stop();
      }
    }
  };

public:
  explicit Application(base::Executor &executor, Registry registry, bool smoke = false)
      : registry_(std::move(registry)), executor_(executor), window_(executor),
        popup_(
            executor, window_, tree,
            [this](SkCanvas &canvas, const ui::Tree &view, const window::Configuration &config) {
              auto *faces = fonts_.at(config.scale);
              return faces &&
                     (view.root().element.role == ui::Role::Menu
                          ? ui::paint(canvas, view, *faces, pictures_, appearance_.colors)
                          : ui::paintDropDown(canvas, view, *faces, pictures_, appearance_.colors));
            },
            [this] { invalidate(); },
            [this] {
              if (!running_ && work == 0 && popup_.idle()) {
                executor_.stop();
              }
            },
            [this](std::string_view text) {
              auto *faces = fonts_.at(window_.configuration().scale);
              return faces ? faces->measure(text) : float(text.size()) * 8;
            }),
        changed_{executor, false, {}}, smoke_(smoke) {
    form.save = [this] {
      if (!running_ || form.busy) {
        return;
      }
      form.busy = true;
      form.status = "Updating the preview...";
      executor_.spawn(apply(form.lifetime.token()));
      invalidate();
    };
  }
  Form form;
  ui::Tree tree;
  int result = 0;
  unsigned work = 0;
  unsigned frames = 0;

  base::Task start(base::Channel channel = {}) {
    Work held(*this);
    auto opened = channel.valid() ? co_await window_.attach(std::move(channel))
                                  : co_await window_.open("Settings");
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
    repeatTimer_ = base::Timer::create();
    invalidate();
    executor_.spawn(render());
    executor_.spawn(input());
    executor_.spawn(configure());
  }
  void stop() {
    running_ = false;
    watchers_.clear();
    form.lifetime.cancel();
    popup_.stop();
    window_.stop();
    timer_.close();
    repeatTimer_.close();
    changed_.set();
    if (!work && popup_.idle()) {
      executor_.stop();
    }
  }
  void close() { window_.close(); }

private:
  void fail(const char *message) {
    base::logError("%s", message);
    result = 1;
    stop();
  }
  void invalidate() {
    if (!running_) {
      return;
    }
    if (!tree.update(form.view())) {
      fail("Invalid Settings declaration.");
      return;
    }
    popup_.refresh();
    dirty_ = true;
    changed_.set();
  }
  base::Task apply(std::weak_ptr<bool> lifetime) {
    Work held(*this);
    auto live = lifetime.lock();
    if (!running_ || !live || !*live) {
      co_return;
    }
    timer_ = base::Timer::create();
    timer_.setAfter(std::chrono::microseconds(500000));
    auto status = co_await base::Awaitable(executor_, timer_.handle());
    timer_.close();
    if (!running_ || !*live || status != SystemCallError::kSuccess) {
      co_return;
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
      invalidate();
      co_return;
    }
    form.busy = false;
    form.status = "Preview updated; preferences saved.";
    invalidate();
  }
  // Tells the compositor the cursor the control under the pointer wants, when it changes. A refusal
  // is harmless: the cursor stays as it was.
  base::Async<bool> followCursor() {
    auto wanted = tree.cursor();
    if (wanted == cursor_) {
      co_return true;
    }
    cursor_ = wanted;
    co_return co_await window_.setCursor(wanted);
  }
  base::Task input() {
    Work held(*this);
    std::vector<window::Event> events;
    while (running_) {
      if (!co_await window_.input(events)) {
        if (running_) {
          fail("Settings input disconnected.");
        }
        co_return;
      }
      if (!running_) {
        co_return;
      }
      for (const auto &event : events) {
        if (event.kind == window::Input::kClose) {
          stop();
          co_return;
        }
        bool changed = popup_.accept(event);
        if (popup_.clipboardPending()) {
          changed = co_await popup_.clipboard() || changed;
          if (!running_) {
            co_return;
          }
        }
        if (changed) {
          invalidate();
        }
      }
      // A newly held scroll arrow or channel starts the repeat's first, longer delay.
      if (running_ && tree.repeating() && !repeatHeld_) {
        repeatTimer_.setAfter(std::chrono::microseconds(ui::ScrollBar::kRepeatDelay));
        if (!repeatWaiting_) {
          executor_.spawn(repeat());
        }
      }
      repeatHeld_ = tree.repeating();
      co_await followCursor();
    }
  }
  // Scrolls again on ScrollBar's schedule while an arrow or channel is held. Only one runs at a
  // time; a new hold rearms its timer rather than starting another.
  base::Task repeat() {
    Work held(*this);
    repeatWaiting_ = true;
    while (running_) {
      auto status = co_await base::Awaitable(executor_, repeatTimer_.handle());
      if (!running_ || status != SystemCallError::kSuccess || !tree.repeating()) {
        break;
      }
      if (tree.repeat()) {
        invalidate();
      }
      repeatTimer_.setAfter(std::chrono::microseconds(ui::ScrollBar::kRepeatInterval));
    }
    repeatWaiting_ = false;
  }
  base::Task configure() {
    Work held(*this);
    while (running_) {
      if (!co_await window_.reconfigured()) {
        if (running_) {
          fail("Settings configuration disconnected.");
        }
        co_return;
      }
      if (running_) {
        tree.cancel();
        popup_.refresh();
        invalidate();
      }
    }
  }
  base::Task render() {
    Work held(*this);
    while (running_) {
      if (!dirty_) {
        co_await changed_;
        if (!running_) {
          break;
        }
        if (!dirty_) {
          continue;
        }
      }
      auto frame = co_await window_.acquire();
      if (!running_) {
        break;
      }
      if (!frame.valid()) {
        fail("Could not acquire a Settings frame.");
        break;
      }
      auto configuration = frame.configuration();
      auto *faces = fonts_.at(configuration.scale);
      if (!faces) {
        fail("Could not size the Settings font.");
        break;
      }
      // Buttons are as wide as their labels, measured with the faces the window draws with.
      tree.measure([this](std::string_view value) {
        auto *current = fonts_.current();
        return current ? current->measure(value) : 0.0f;
      });
      tree.layout(configuration.width, configuration.height);
      popup_.refresh();
      dirty_ = false;
      auto surface = frame.surface();
      {
        auto raster =
            drawing::wrapRaster({surface.pixels, surface.width, surface.height, surface.stride});
        if (!raster ||
            !ui::paint(*raster->getCanvas(), tree, *faces, pictures_, appearance_.colors)) {
          fail("Could not paint Settings.");
          break;
        }
      }
      window::Rectangle damage{0, 0, surface.width, surface.height};
      auto outcome = co_await window_.commit(std::move(frame), &damage, 1);
      if (!running_) {
        break;
      }
      if (outcome == window::CommitResult::kReconfigured) {
        invalidate();
        continue;
      }
      if (outcome != window::CommitResult::kPresented) {
        fail("Could not present Settings.");
        break;
      }
      ++frames;
      if (smoke_) {
        form.save();
        stop();
      }
    }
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
          invalidate();
        }
      });
      watchers_.push_back(std::make_unique<Watcher>(
          executor_, *store, registry_.roots(), name, [this, name](const Diagnostic &error) {
            form.status = "Could not read " + name + " settings: " + error.format();
            invalidate();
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
      invalidate();
    });
  }

  Registry registry_;
  // Declared after the registry, so they stop before the stores they reload are destroyed.
  std::vector<std::unique_ptr<Watcher>> watchers_;
  base::Executor &executor_;
  window::Window window_;
  ui::ControlPopup popup_;
  Wake changed_;
  base::Timer timer_;
  base::Timer repeatTimer_;
  bool repeatHeld_ = false, repeatWaiting_ = false;
  std::string_view cursor_;
  ui::Appearance appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();
  bool smoke_ = false, running_ = true, dirty_ = true;
};
} // namespace desktop::settings
