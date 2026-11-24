#pragma once
#include <base/async.h>
#include <base/log.h>
#include <base/timer.h>
#include <functional>
#include <memory>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <ui/appearance.h>
#include <ui/files/listing.h>
#include <ui/fonts.h>
#include <ui/host.h>
#include <ui/settings/form.h>
#include <utility>

namespace desktop::settings {
// A window showing a Form over a registry's domains: the Settings window over the system's, or an
// application's settings window over its own domain (Registry::adopt). It follows each domain's
// user file while open, writes edits on Apply, and draws in the system's appearance. It opens
// floating rather than as a tab, beside whatever windows it is the settings of. A path setting's
// Browse opens a file dialog over it.
//
// Owns the window and coroutine resources. Stop, drain the executor, then close.
class FormWindow {
  struct Work {
    FormWindow &owner;
    explicit Work(FormWindow &owner) : owner(owner) { ++owner.work; }
    ~Work() {
      --owner.work;
      owner.stopIfIdle();
    }
  };

public:
  struct Options {
    // The window's name, as its frame shows it.
    std::string name = "Settings";
    // Presents one frame, applies the form and stops, for a test that the window works at all.
    bool smoke = false;
    // The domain or page shown first, such as "system.display"; empty, or a name with neither,
    // shows the first.
    std::string domain;
    // Pages of the window's own, after the domains (Form::Page).
    std::vector<Form::Page> pages;
    // The applications an application setting chooses among (Form::applications), if any does.
    std::function<std::vector<Form::Choice>()> applications;
  };

  FormWindow(base::Executor &executor, Registry registry, Options options)
      : registry_(std::move(registry)), executor_(executor), options_(std::move(options)),
        host(
            executor, [this] { return view(); }, fonts_, pictures_, appearance_.colors,
            hostOptions()),
        dialog_(executor, host), smoke_(options_.smoke) {
    form.pages = std::move(options_.pages);
    form.applications = std::move(options_.applications);
    form.fontFamilies = ui::installedFamilies;
    form.save = [this] {
      if (!running_ || form.busy) {
        return;
      }
      form.busy = true;
      form.status = "Updating the preview...";
      host.perform([this, lifetime = form.lifetime.token()] { return apply(lifetime); });
      host.invalidate();
    };
    // The path chosen becomes the field's preview, which Apply saves like any other edit. The field
    // is found again by its key, since the form may have been rebuilt while the dialog was open.
    form.browse = [this](Form::Field &field, std::vector<ui::files::Filter> types) {
      if (!running_) {
        return;
      }
      dialog_.show({.title = "Choose " + field.title,
                    .path = field.content.get(),
                    .filters = std::move(types),
                    .chosen = [this, key = field.key](ui::files::SystemFileDialog::Chosen made) {
                      if (auto *chosen = form.field(key)) {
                        chosen->content.set(std::move(made.path));
                        form.status = "Preview updated; not yet applied.";
                      }
                    }});
      host.invalidate();
    };
  }
  Form form;
  int result = 0;
  unsigned work = 0;

  base::Task start(base::Channel channel = {}) {
    Work held(*this);
    const bool own = !channel.valid();
    auto opened = channel.valid()
                      ? co_await host.window().attach(std::move(channel))
                      : co_await host.window().open(options_.name.c_str(), window::Role::kTiled,
                                                    window::Presentation::kFloating);
    if (!running_) {
      co_return;
    }
    if (!opened) {
      fail("Could not open the settings window.");
      co_return;
    }
    loadModel();
    follow();
    style();
    // Its own, not a window a test made for it. Half the screen, where a floating window opens with
    // no size of its own, is too little to read a form in. The compositor keeps it on the screen.
    if (own) {
      (void)co_await host.window().setSize(width(), height());
      if (!running_) {
        co_return;
      }
    }
    if (!fonts_.open(appearance_)) {
      fail("Could not load the settings window's font.");
      co_return;
    }
    host.start();
  }
  void stop() {
    running_ = false;
    watchers_.clear();
    ownAppearance_.reset();
    form.lifetime.cancel();
    dialog_.cancel();
    host.stop();
    timer_.close();
    stopIfIdle();
  }
  void close() { host.close(); }

private:
  // The size it asks for, in logical units. With several pages, as the system's Settings window
  // has, room for the list of them and a page wider than Form::kWidth beside it; with one domain,
  // as an application's settings window has, the form's width and its margins.
  bool paged() const { return registry_.domains().size() + form.pages.size() > 1; }
  uint32_t width() const { return paged() ? 760 : static_cast<uint32_t>(Form::kWidth) + 16; }
  uint32_t height() const { return paged() ? 620 : 540; }

  // The form. A file dialog over it is the Open service's, in a dialog of this window.
  ui::Element view() { return form.view(); }

  ui::WindowHost::Options hostOptions() {
    ui::WindowHost::Options options;
    options.name = options_.name;
    options.tooltips = true;
    // The form keeps its own margin, so that its status bar runs along the window's bottom edge.
    options.padding = 0;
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
    form.status = "Applied.";
    co_return true;
  }
  void loadModel() {
    form.build(registry_);
    form.select(options_.domain);
    form.status = form.empty() ? "No settings schemas are installed." : "";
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

  // Draws in the installed appearance and follows changes to it. A registry that already holds and
  // watches the domain is read rather than a second store opened; any other opens its own.
  void style() {
    auto *store = registry_.domain("system.appearance");
    if (store == nullptr) {
      ownAppearance_ = std::make_unique<ui::AppearanceSettings>();
      appearance_ = ownAppearance_->current();
      ownAppearance_->follow(executor_, [this] {
        if (!running_ || ownAppearance_->current() == appearance_) {
          return;
        }
        appearance_ = ownAppearance_->current();
        fonts_.restyle(appearance_);
        host.invalidate();
      });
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
  Options options_;
  // The appearance, when the registry does not hold it.
  std::unique_ptr<ui::AppearanceSettings> ownAppearance_;
  // What the host draws with, declared before it so they outlive it.
  ui::Appearance appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();

public:
  ui::WindowHost host;

private:
  ui::files::SystemFileDialog dialog_;
  base::Timer timer_;
  bool smoke_ = false, running_ = true;
};
} // namespace desktop::settings
