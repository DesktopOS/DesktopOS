#pragma once
#include "model.h"
#include <base/log.h>
#include <base/timer.h>
#include <drawing/raster.h>
#include <settings/store.h>
#include <ui/input.h>
#include <ui/paint.h>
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
      if (--owner.work == 0 && !owner.running_) {
        owner.executor_.stop();
      }
    }
  };

public:
  explicit Application(base::Executor &executor, Schema schema, bool smoke = false,
                       SettingsPaths paths = {"/Desktop/Configuration/Settings.toml",
                                              "/Home/Settings.toml"})
      : store_(std::move(schema)), settingsPaths_(std::move(paths)), executor_(executor),
        window_(executor), changed_{executor, false, {}}, smoke_(smoke) {
    model.save = [this] {
      if (!running_ || model.busy) {
        return;
      }
      model.busy = true;
      model.status = "Updating the preview...";
      executor_.spawn(apply(model.lifetime.token()));
      invalidate();
    };
  }
  Model model;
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
    Diagnostic error;
    if (!store_.load(settingsPaths_, error)) {
      base::logError("Could not load settings: %s", error.format().c_str());
      model.status = "Using defaults; the settings file is invalid.";
    } else {
      loadModel();
    }
    font_ = font::Font::open("NotoSans-Regular");
    if (!font_) {
      fail("Could not load the Settings font.");
      co_return;
    }
    invalidate();
    executor_.spawn(render());
    executor_.spawn(input());
    executor_.spawn(configure());
  }
  void stop() {
    running_ = false;
    model.lifetime.cancel();
    window_.stop();
    timer_.close();
    changed_.set();
    if (!work) {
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
    if (!tree.update(model.view())) {
      fail("Invalid Settings declaration.");
      return;
    }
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
    timer_.set(kSystemCallTimerRelative, 500000);
    auto status = co_await base::Awaitable(executor_, timer_.handle());
    timer_.close();
    if (!running_ || !*live || status != SystemCallError::kSuccess) {
      co_return;
    }
    Diagnostic error;
    if (!saveModel(error)) {
      model.busy = false;
      model.status = "Could not save settings: " + error.format();
      invalidate();
      co_return;
    }
    model.busy = false;
    model.status = "Preview updated; preferences saved.";
    invalidate();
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
        if (input_.accept(tree, event)) {
          invalidate();
        }
      }
    }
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
      if (scale_ != configuration.scale) {
        text_.reset();
        face_ = font_->at(window::pixelsFor(14, configuration.scale));
        if (!face_) {
          fail("Could not size the Settings font.");
          break;
        }
        text_ = std::make_unique<drawing::Text>(*face_);
        scale_ = configuration.scale;
      }
      tree.layout(configuration.width, configuration.height);
      dirty_ = false;
      auto surface = frame.surface();
      {
        auto raster =
            drawing::wrapRaster({surface.pixels, surface.width, surface.height, surface.stride});
        if (!raster || !ui::paint(*raster->getCanvas(), tree, *text_, scale_ / 120.0f)) {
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
        model.save();
        stop();
      }
    }
  }
  void loadModel() {
    if (const auto *value = store_.get("desktop.name"); value && value->isString()) {
      model.name.set(value->asString());
    }
    if (const auto *value = store_.get("desktop.notifications"); value && value->isBoolean()) {
      model.notifications.set(value->asBoolean());
    }
    if (const auto *value = store_.get("desktop.reducedMotion"); value && value->isBoolean()) {
      model.reducedMotion.set(value->asBoolean());
    }
    if (const auto *value = store_.get("desktop.features"); value && value->isArray()) {
      for (size_t index = 0; index < value->asArray().size(); ++index) {
        if (value->asArray()[index].isBoolean()) {
          model.setFeature(index, value->asArray()[index].asBoolean());
        }
      }
    }
    model.status = "Loaded settings; changes are saved to /Home/Settings.toml.";
  }

  bool saveModel(Diagnostic &error) {
    std::vector<SettingUpdate> updates{
        {"desktop.name", Value(model.name.get())},
        {"desktop.notifications", Value(model.notifications.get())},
        {"desktop.reducedMotion", Value(model.reducedMotion.get())},
    };
    Value::Array features;
    for (size_t index = 0; index < 8; ++index) {
      features.emplace_back(model.feature(index));
    }
    updates.push_back({"desktop.features", Value(std::move(features))});
    return store_.setMany(updates, error) && store_.save(error);
  }

  Store store_;
  SettingsPaths settingsPaths_;
  base::Executor &executor_;
  window::Window window_;
  Wake changed_;
  base::Timer timer_;
  ui::Input input_;
  std::unique_ptr<font::Font> font_;
  std::unique_ptr<font::Face> face_;
  std::unique_ptr<drawing::Text> text_;
  uint32_t scale_ = 0;
  bool smoke_ = false, running_ = true, dirty_ = true;
};
} // namespace desktop::settings
