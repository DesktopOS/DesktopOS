#pragma once
#include "drawing.h"
#include <base/log.h>
#include <base/stats.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <keyboard.capnp.h>
#include <unistd.h>
#include <utility>
#include <window/window.h>

namespace desktop::demo {

// Owns one window on the supplied executor. Stop and drain before destruction.
class Application {
  // Shorter than the laptop panel's 16.64 ms refresh, so that where commits are answered at a
  // refresh the answer, not this, sets the rate.
  static constexpr uint64_t kShortestFrame = 16'000;

  static uint64_t micros() {
    uint64_t seconds = 0, nanos = 0;
    base::check(base::clockGet(kSystemCallClockMonotonic, &seconds, &nanos));
    return seconds * 1000000 + nanos / 1000;
  }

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

public:
  Application(base::Executor &owner, uint32_t frameLimit, bool paths = false)
      : executor(owner), frameLimit_(frameLimit), paths_(paths) {}
  base::Executor &executor;
  int result = 0;

  uint32_t frames() const { return frames_; }

  base::Task start(base::Channel channel = {}) {
    auto opened = channel.valid() ? co_await window_.attach(std::move(channel))
                                  : co_await window_.open("Skia drawing");
    if (!opened) {
      fail("Could not open the drawing window.");
      co_return;
    }
    font_ = font::Font::open("NotoSans-Regular");
    if (!font_) {
      fail("Could not load NotoSans-Regular.");
      co_return;
    }
    executor.spawn(render());
    executor.spawn(input());
    executor.spawn(configure());
  }

  void stop() {
    running_ = false;
    window_.stop();
    timer_.close();
    changed_.set();
    executor.stop();
  }

  void close() { window_.close(); }

private:
  void fail(const char *message) {
    base::logError("%s", message);
    result = 1;
    stop();
  }

  void invalidate() {
    dirty_ = true;
    full_ = true;
    timer_.close();
    changed_.set();
  }

  base::Task input() {
    std::vector<window::Event> events;
    while (running_) {
      if (!co_await window_.input(events)) {
        if (running_) {
          fail("Window input disconnected.");
        }
        co_return;
      }
      for (const auto &event : events) {
        if (event.kind == window::Input::kClose) {
          stop();
          co_return;
        }
        if (event.kind == window::Input::kKey && event.key == static_cast<uint16_t>(::Key::SPACE) &&
            event.keyAction == static_cast<uint8_t>(::KeyAction::PRESS)) {
          playing_ = !playing_;
          invalidate();
        }
      }
    }
  }

  base::Task configure() {
    while (running_) {
      if (!co_await window_.reconfigured()) {
        if (running_) {
          fail("Window configuration disconnected.");
        }
        co_return;
      }
      invalidate();
    }
  }

  base::Task render() {
    window::Rectangle previous;
    uint32_t generation = 0;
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
        fail("Could not acquire a drawing frame.");
        break;
      }
      const auto configuration = frame.configuration();
      if (faceScale_ != configuration.scale) {
        scene_.reset();
        title_ = font_->at(window::pixelsFor(22, configuration.scale));
        body_ = font_->at(window::pixelsFor(14, configuration.scale));
        faceScale_ = configuration.scale;
      }
      if (!title_ || !body_) {
        fail("Could not create drawing fonts.");
        break;
      }
      if (!scene_) {
        scene_ = std::make_unique<SkiaScene>(*title_, *body_);
      }
      auto full = std::exchange(full_, false) || generation != configuration.generation;
      dirty_ = false;
      const auto surface = frame.surface();
      const auto start = micros();
      const drawing::Raster target{surface.pixels, surface.width, surface.height, surface.stride};
      const Drawing drawing{configuration.width, configuration.height, configuration.scale, tick_,
                            playing_};
      window::Rectangle moving;
      if (!paintRaster(*scene_, target, drawing, moving, paths_)) {
        fail("Could not paint the drawing frame with Skia.");
        break;
      }
      const auto painted = micros();
      auto damage =
          full ? window::Rectangle{0, 0, surface.width, surface.height} : previous.join(moving);
      auto outcome = co_await window_.commit(std::move(frame), &damage, 1);
      const auto completed = micros();
      if (!running_) {
        break;
      }
      if (outcome == window::CommitResult::kReconfigured) {
        invalidate();
        continue;
      }
      if (outcome != window::CommitResult::kPresented) {
        fail("Could not present a drawing frame.");
        break;
      }
      previous = moving;
      generation = configuration.generation;
      paintTime_ += painted - start;
      commitTime_ += completed - painted;
      ++frames_;
      if (frameLimit_ && frames_ == frameLimit_) {
        base::logInfo(
            "ui-demo: %u frames, %ux%u pixels, scale %u/120, paint mean %llu us, "
            "commit mean %llu us, two-buffer pixel storage %llu bytes.",
            frames_, surface.width, surface.height, configuration.scale,
            static_cast<unsigned long long>(paintTime_ / frames_),
            static_cast<unsigned long long>(commitTime_ / frames_),
            static_cast<unsigned long long>(uint64_t(surface.stride) * surface.height * 2));
        std::vector<stats::Process> processes;
        if (stats::readProcesses(processes)) {
          for (const auto &process : processes) {
            if (process.id == static_cast<uint64_t>(getpid())) {
              base::logInfo("ui-demo: memory snapshot: resident %llu, private %llu, page tables "
                            "%llu pages.",
                            static_cast<unsigned long long>(process.residentPages),
                            static_cast<unsigned long long>(process.privatePages),
                            static_cast<unsigned long long>(process.tablePages));
            }
          }
        } else {
          base::logInfo("ui-demo: memory snapshot unavailable.");
        }
        stop();
        break;
      }
      // The answered commit paces the animation: on the GPU it comes when the frame is on the
      // screen. On the CPU it comes once flushed, with no refresh to wait for, so a frame also
      // lasts at least kShortestFrame from when painting began.
      if (playing_ && !dirty_) {
        auto status = SystemCallError::kSuccess;
        if (micros() < start + kShortestFrame) {
          timer_ = base::Timer::create();
          timer_.set(kSystemCallTimerAbsolute, start + kShortestFrame);
          status = co_await base::Awaitable(executor, timer_.handle());
          timer_.close();
        }
        if (running_ && playing_ && status == SystemCallError::kSuccess) {
          ++tick_;
          dirty_ = true;
        }
      }
    }
  }

  window::Window window_{executor};
  Wake changed_{executor, false, {}};
  base::Timer timer_;
  std::unique_ptr<font::Font> font_;
  std::unique_ptr<font::Face> title_;
  std::unique_ptr<font::Face> body_;
  std::unique_ptr<SkiaScene> scene_;
  uint32_t faceScale_ = 0;
  uint32_t frameLimit_ = 0;
  uint32_t frames_ = 0;
  uint64_t tick_ = 0;
  uint64_t paintTime_ = 0;
  uint64_t commitTime_ = 0;
  bool paths_ = false;
  bool running_ = true;
  bool playing_ = true;
  bool dirty_ = true;
  bool full_ = true;
};

} // namespace desktop::demo
