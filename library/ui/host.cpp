#include <algorithm>
#include <base/log.h>
#include <drawing/raster.h>
#include <ui/host.h>
#include <utility>

namespace desktop::ui {
// Releases the work reserved when its coroutine was spawned. Reserving before spawning counts a
// coroutine that has not started yet, since it may first run on a later executor turn.
struct WindowHost::Work {
  WindowHost &host;
  explicit Work(WindowHost &host) : host(host) {}
  ~Work() {
    --host.work_;
    host.checkIdle();
  }
};
struct WindowHost::Changed {
  WindowHost &host;
  bool await_ready() const { return host.dirty_ || !host.running_; }
  void await_suspend(std::coroutine_handle<> next) { host.waiter_ = next; }
  void await_resume() const {}
};

WindowHost::WindowHost(base::Executor &executor, std::function<Element()> view, Fonts &fonts,
                       const Pictures &pictures, const Colors &colors, Options options)
    : executor_(executor), view_(std::move(view)), fonts_(fonts), pictures_(pictures),
      colors_(colors), options_(std::move(options)), window_(executor),
      popup_(
          executor, window_, tree_,
          [this](SkCanvas &canvas, const Tree &shown, const window::Configuration &config) {
            auto *faces = fonts_.at(config.scale);
            return faces && (shown.root().element.role == Role::Menu
                                 ? paint(canvas, shown, *faces, pictures_, colors_)
                                 : paintDropDown(canvas, shown, *faces, pictures_, colors_));
          },
          [this] { invalidate(); }, [this] { checkIdle(); },
          [this](std::string_view text) { return measure(text); }) {
  if (options_.tooltips) {
    tooltip_ = std::make_unique<TooltipPopup>(
        executor, window_, tree_,
        [this](std::string_view text) {
          auto *faces = fonts_.at(window_.configuration().scale);
          return faces ? tooltipSize(text, *faces) : Rect{};
        },
        [this](SkCanvas &canvas, std::string_view text, const window::Configuration &config) {
          auto *faces = fonts_.at(config.scale);
          if (!faces) {
            return false;
          }
          paintTooltip(canvas, text, {0, 0, float(config.width), float(config.height)}, *faces,
                       colors_);
          return faces->text().valid();
        },
        [this] { checkIdle(); });
  }
}
WindowHost::~WindowHost() = default;

float WindowHost::measure(std::string_view text) {
  auto *faces = fonts_.at(window_.configuration().scale);
  return faces ? faces->measure(text) : float(text.size()) * 8;
}

bool WindowHost::start() {
  if (!running_ || started_) {
    return false;
  }
  started_ = true;
  if (!tree_.update(view_())) {
    end(End::Failed, "the declaration is invalid");
    return false;
  }
  repeatTimer_ = base::Timer::create();
  work_ += 3;
  executor_.spawn(render());
  executor_.spawn(input());
  executor_.spawn(configure());
  return true;
}

void WindowHost::invalidate() {
  if (!running_ || !started_) {
    return;
  }
  if (!tree_.update(view_())) {
    end(End::Failed, "the declaration is invalid");
    return;
  }
  popup_.refresh();
  dirty_ = true;
  if (waiter_) {
    executor_.ready(std::exchange(waiter_, {}));
  }
}

void WindowHost::stop() {
  if (!running_) {
    return;
  }
  running_ = false;
  popup_.stop();
  if (tooltip_) {
    tooltip_->stop();
  }
  window_.stop();
  repeatTimer_.close();
  if (waiter_) {
    executor_.ready(std::exchange(waiter_, {}));
  }
  checkIdle();
}

bool WindowHost::idle() const {
  return work_ == 0 && popup_.idle() && (!tooltip_ || tooltip_->idle());
}

void WindowHost::checkIdle() {
  if (running_ || idled_ || !idle()) {
    return;
  }
  idled_ = true;
  if (drainWaiter_) {
    executor_.ready(std::exchange(drainWaiter_, {}));
  }
  if (options_.idle) {
    options_.idle();
  }
}

base::Async<bool> WindowHost::drain() {
  stop();
  struct Idle {
    WindowHost &host;
    bool await_ready() const { return host.idle(); }
    void await_suspend(std::coroutine_handle<> next) { host.drainWaiter_ = next; }
    void await_resume() const {}
  };
  co_await Idle{*this};
  co_return true;
}

const Id &WindowHost::tooltipTarget() const {
  static const Id none;
  return tooltip_ ? tooltip_->target() : none;
}

void WindowHost::quietTooltips(bool quiet) {
  quiet_ = quiet;
  this->quiet();
}

// A tooltip gives way to the owner's other windows and to this one's own popups.
void WindowHost::quiet() {
  if (tooltip_ && (quiet_ || !popup_.idle())) {
    tooltip_->dismiss();
  }
}

void WindowHost::end(End reason, const char *what) {
  if (!running_) {
    return;
  }
  if (reason != End::Closed) {
    base::logError("The %s window stopped: %s.", options_.name.c_str(), what);
  }
  stop();
  if (options_.ended) {
    options_.ended(reason);
  }
}

base::Task WindowHost::input() {
  Work held(*this);
  std::vector<window::Event> events;
  while (running_) {
    if (!co_await window_.input(events)) {
      end(End::Disconnected, "its input ended");
      co_return;
    }
    for (const auto &event : events) {
      if (!running_) {
        co_return;
      }
      if (options_.intercept && options_.intercept(event)) {
        continue;
      }
      if (event.kind == window::Input::kClose) {
        end(End::Closed, "");
        co_return;
      }
      if (tooltip_) {
        tooltip_->accept(event);
        quiet();
      }
      bool changed = popup_.accept(event);
      if (popup_.clipboardPending()) {
        changed = co_await popup_.clipboard() || changed;
        if (!running_) {
          co_return;
        }
      }
      if (options_.handled) {
        options_.handled(event, changed);
      }
      if (changed) {
        invalidate();
      }
    }
    if (!running_) {
      co_return;
    }

    // A newly held scroll arrow or channel starts the repeat's first, longer delay.
    if (tree_.repeating() && !repeatHeld_) {
      repeatTimer_.setAfter(std::chrono::microseconds(ScrollBar::kRepeatDelay));
      if (!repeatWaiting_) {
        repeatWaiting_ = true;
        ++work_;
        executor_.spawn(repeat());
      }
    }
    repeatHeld_ = tree_.repeating();

    // A refusal leaves the cursor as it was, which is harmless.
    if (auto wanted = tree_.cursor(); wanted != cursor_) {
      cursor_ = wanted;
      (void)co_await window_.setCursor(wanted);
    }
  }
}

// Scrolls again on ScrollBar's schedule while an arrow or channel is held. Only one runs at a time;
// a new hold rearms its timer rather than starting another.
base::Task WindowHost::repeat() {
  Work held(*this);
  while (running_) {
    auto status = co_await base::Awaitable(executor_, repeatTimer_.handle());
    if (!running_ || status != SystemCallError::kSuccess || !tree_.repeating()) {
      break;
    }
    if (tree_.repeat()) {
      invalidate();
    }
    repeatTimer_.setAfter(std::chrono::microseconds(ScrollBar::kRepeatInterval));
  }
  repeatWaiting_ = false;
}

base::Task WindowHost::configure() {
  Work held(*this);
  while (running_) {
    if (!co_await window_.reconfigured()) {
      end(End::Disconnected, "its configuration ended");
      co_return;
    }
    if (running_) {
      tree_.cancel();
      invalidate();
    }
  }
}

base::Task WindowHost::render() {
  Work held(*this);
  while (running_) {
    co_await Changed{*this};
    if (!running_) {
      break;
    }
    auto frame = co_await window_.acquire();
    if (!running_) {
      break;
    }
    if (!frame.valid()) {
      end(End::Failed, "a frame could not be acquired");
      break;
    }
    auto configuration = frame.configuration();
    auto *faces = fonts_.at(configuration.scale);
    if (!faces) {
      end(End::Failed, "its font could not be sized");
      break;
    }
    // Buttons are as wide as their labels, measured with the faces the window draws with.
    tree_.measure([this](std::string_view value) {
      auto *current = fonts_.current();
      return current ? current->measure(value) : 0.0f;
    });
    tree_.layout(configuration.width,
                 std::max(0.0f, static_cast<float>(configuration.height) - options_.footer),
                 options_.padding);
    popup_.refresh();
    if (tooltip_) {
      tooltip_->refresh();
      quiet();
    }
    dirty_ = false;
    auto surface = frame.surface();
    {
      auto raster =
          drawing::wrapRaster({surface.pixels, surface.width, surface.height, surface.stride});
      if (!raster || !paint(*raster->getCanvas(), tree_, *faces, pictures_, colors_)) {
        end(End::Failed, "a frame could not be painted");
        break;
      }
      if (options_.decorate) {
        options_.decorate(*raster->getCanvas(), *faces, configuration);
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
      end(End::Failed, "a frame could not be presented");
      break;
    }
    ++frames_;
    if (options_.presented) {
      options_.presented();
    }
  }
}
} // namespace desktop::ui
