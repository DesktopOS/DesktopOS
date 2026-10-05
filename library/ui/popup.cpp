#include <base/timer.h>
#include <cmath>
#include <drawing/raster.h>
#include <ui/popup.h>
#include <utility>

namespace desktop::ui {
struct TooltipPopup::Session {
  base::Executor &executor;
  window::Window window;
  base::Timer timer = base::Timer::create();
  Id target;
  Rect anchor, size;
  std::string text;
  unsigned work = 1;
  bool running = true, dirty = true;
  std::coroutine_handle<> waiter;
  Session(base::Executor &executor, const Node &node, Rect size)
      : executor(executor), window(executor), target(node.element.id), anchor(node.bounds),
        size(size), text(node.element.tooltip) {}
  void wake() {
    dirty = true;
    if (waiter) {
      executor.ready(std::exchange(waiter, {}));
    }
  }
  bool await_ready() const { return dirty || !running; }
  void await_suspend(std::coroutine_handle<> next) { waiter = next; }
  void await_resume() {}
};
struct TooltipPopup::Work {
  TooltipPopup &owner;
  explicit Work(TooltipPopup &owner) : owner(owner) {}
  ~Work() {
    if (--owner.session_->work == 0) {
      owner.finish();
    }
  }
};
TooltipPopup::TooltipPopup(base::Executor &executor, window::Window &parent, Tree &tree, Size size,
                           Paint paint, std::function<void()> idleCallback)
    : executor_(executor), parent_(parent), tree_(tree), size_(std::move(size)),
      paint_(std::move(paint)), idleCallback_(std::move(idleCallback)) {}
TooltipPopup::~TooltipPopup() = default;
void TooltipPopup::close() {
  if (session_ && session_->running) {
    session_->running = false;
    session_->timer.close();
    session_->window.stop();
    session_->wake();
  }
}
void TooltipPopup::dismiss() {
  if (!target_.empty()) {
    suppressed_ = target_;
  }
  target_.clear();
  close();
}
void TooltipPopup::stop() {
  stopped_ = true;
  dismiss();
}
void TooltipPopup::finish() {
  session_->window.close();
  session_.reset();
  refresh();
  if (idle() && idleCallback_) {
    idleCallback_();
  }
}
void TooltipPopup::accept(const window::Event &event) {
  if (event.kind == window::Input::kMotion || event.kind == window::Input::kEnter) {
    x_ = event.x;
    y_ = event.y;
    inside_ = true;
    refresh();
  } else if (event.kind == window::Input::kLeave || event.kind == window::Input::kReset) {
    inside_ = false;
    suppressed_.clear();
    target_.clear();
    close();
  } else if (event.kind == window::Input::kButton || event.kind == window::Input::kKey ||
             event.kind == window::Input::kScroll || event.kind == window::Input::kUnfocused) {
    dismiss();
  }
}
void TooltipPopup::refresh() {
  if (stopped_) {
    return;
  }
  if (!tree_.pressed().empty() || !tree_.opened().empty() || !tree_.colorOpened().empty()) {
    target_.clear();
    close();
    return;
  }
  auto *node = inside_ ? tree_.tooltipAt(x_, y_) : nullptr;
  Id pointed = node ? node->element.id : Id{};
  if (pointed != suppressed_) {
    suppressed_.clear();
  }
  target_ = pointed == suppressed_ ? Id{} : pointed;
  if (session_) {
    const auto &anchor = session_->anchor;
    if (target_ != session_->target || !node || anchor.x != node->bounds.x ||
        anchor.y != node->bounds.y || anchor.width != node->bounds.width ||
        anchor.height != node->bounds.height) {
      close();
    } else if (session_->running) {
      auto size = size_(node->element.tooltip);
      if (size.width > session_->size.width || size.height > session_->size.height) {
        close();
      } else if (session_->text != node->element.tooltip) {
        session_->text = node->element.tooltip;
        session_->wake();
      } else {
        session_->wake(); // Appearance changes can repaint the same text.
      }
    }
    return;
  }
  if (!target_.empty() && node) {
    session_ = std::make_unique<Session>(executor_, *node, size_(node->element.tooltip));
    executor_.spawn(open());
  }
}
base::Task TooltipPopup::open() {
  Work held(*this);
  auto &session = *session_;
  if (!session.running) {
    co_return;
  }
  session.timer.set(kSystemCallTimerRelative, kDelay);
  auto elapsed = co_await base::Awaitable(executor_, session.timer.handle());
  if (!session.running || elapsed != SystemCallError::kSuccess) {
    co_return;
  }
  auto b = session.anchor;
  auto width = static_cast<uint32_t>(std::ceil(session.size.width));
  auto height = static_cast<uint32_t>(std::ceil(session.size.height));
  window::PopupArea anchor{
      static_cast<int32_t>(std::floor(b.x)), static_cast<int32_t>(std::floor(b.y)),
      static_cast<uint32_t>(std::ceil(b.width)), static_cast<uint32_t>(std::ceil(b.height)) + 4};
  auto opened = co_await parent_.openPopup(session.window, anchor, width, height, nullptr, true);
  if (!opened || !session.running) {
    if (session.running) {
      dismiss();
    }
    co_return;
  }
  session.work += 2;
  executor_.spawn(input());
  executor_.spawn(render());
}
base::Task TooltipPopup::input() {
  Work held(*this);
  auto &session = *session_;
  std::vector<window::Event> events;
  while (session.running && co_await session.window.input(events)) {
    if (!session.running) {
      break;
    }
    for (const auto &event : events) {
      if (event.kind == window::Input::kClose || event.kind == window::Input::kReset) {
        dismiss();
        co_return;
      }
    }
  }
  if (session.running) {
    dismiss();
  }
}
base::Task TooltipPopup::render() {
  Work held(*this);
  auto &session = *session_;
  while (session.running) {
    co_await session;
    if (!session.running) {
      break;
    }
    session.dirty = false;
    auto frame = co_await session.window.acquire();
    if (!session.running || !frame.valid()) {
      break;
    }
    auto surface = frame.surface();
    {
      auto raster =
          drawing::wrapRaster({surface.pixels, surface.width, surface.height, surface.stride});
      if (!raster || !paint_(*raster->getCanvas(), session.text, frame.configuration())) {
        break;
      }
    }
    window::Rectangle damage{0, 0, surface.width, surface.height};
    auto outcome = co_await session.window.commit(std::move(frame), &damage, 1);
    if (outcome == window::CommitResult::kReconfigured) {
      session.wake();
    } else if (outcome != window::CommitResult::kPresented) {
      break;
    }
  }
  if (session.running) {
    dismiss();
  }
}

struct ComboPopup::Session {
  base::Executor &executor;
  window::Window window;
  Input input;
  Id combo;
  window::PopupArea area;
  base::Timer timer;
  // Reserve scheduled work before spawning; coroutines may start on a later executor turn.
  unsigned work = 1;
  bool running = true, ready = false, dirty = true;
  bool repeatHeld = false, repeatWaiting = false;
  std::coroutine_handle<> waiter;
  explicit Session(base::Executor &executor, Id id)
      : executor(executor), window(executor), combo(std::move(id)), timer(base::Timer::create()) {}
  void wake() {
    dirty = true;
    if (waiter) {
      executor.ready(std::exchange(waiter, {}));
    }
  }
  bool await_ready() const { return dirty || !running; }
  void await_suspend(std::coroutine_handle<> continuation) { waiter = continuation; }
  void await_resume() {}
};
struct ComboPopup::Work {
  ComboPopup &owner;
  explicit Work(ComboPopup &owner) : owner(owner) {}
  ~Work() {
    if (--owner.session_->work == 0) {
      owner.finish();
    }
  }
};
ComboPopup::ComboPopup(base::Executor &executor, window::Window &parent, Tree &tree, Paint paint,
                       std::function<void()> changed, std::function<void()> idleCallback)
    : executor_(executor), parent_(parent), tree_(tree), paint_(std::move(paint)),
      changed_(std::move(changed)), idleCallback_(std::move(idleCallback)) {}
ComboPopup::~ComboPopup() = default;
void ComboPopup::notify() {
  refresh();
  if (changed_) {
    changed_();
  }
}
void ComboPopup::dismiss() {
  if (!session_ || !session_->running) {
    return;
  }
  session_->running = false;
  session_->window.stop();
  session_->timer.close();
  session_->wake();
}
void ComboPopup::stop() {
  stopped_ = true;
  tree_.cancel();
  dismiss();
}
void ComboPopup::finish() {
  auto old = std::move(session_);
  old->window.close();
  if (tree_.opened() == old->combo) {
    tree_.cancel();
  }
  tree_.listViewport({});
  if (!stopped_) {
    notify();
  }
  if (idleCallback_) {
    idleCallback_();
  }
}
void ComboPopup::refresh() {
  if (stopped_) {
    return;
  }
  if (session_) {
    if (tree_.opened() != session_->combo) {
      dismiss();
    } else {
      session_->wake();
    }
    return;
  }
  if (!tree_.opened().empty()) {
    popupTrigger_ = tree_.opened();
    session_ = std::make_unique<Session>(executor_, tree_.opened());
    executor_.spawn(open());
  }
}
bool ComboPopup::accept(const window::Event &event) {
  if (session_) {
    // Focus moves to the owned popup. Its own focus-loss event dismisses it. Parent pointer
    // events still arrive for a drag begun on the combo field, in owner-relative coordinates.
    if (event.kind == window::Input::kUnfocused || event.kind == window::Input::kLeave) {
      return false;
    }
    if (event.kind == window::Input::kFocused && session_->ready) {
      tree_.cancel();
      dismiss();
    }
  }
  bool changed = parentInput_.accept(tree_, event, popupTrigger_);
  refresh();
  return changed;
}
base::Task ComboPopup::open() {
  Work held(*this);
  auto &session = *session_;
  auto node = tree_.find(session.combo);
  if (!node) {
    dismiss();
    co_return;
  }
  auto b = node->bounds;
  window::PopupArea anchor{static_cast<int32_t>(b.x), static_cast<int32_t>(b.y),
                           static_cast<uint32_t>(b.width), static_cast<uint32_t>(b.height)};
  // Twelve rows bound the initial popup; longer lists use the tree's scrollbar and keyboard.
  auto height = static_cast<uint32_t>(
      std::min(size_t(12), node->element.choices.size()) * DropDown::kRow + 2);
  auto opened =
      co_await parent_.openPopup(session.window, anchor, anchor.width, height, &session.area);
  if (!opened || !session.running || tree_.opened() != session.combo) {
    session.window.stop();
    dismiss();
    co_return;
  }
  session.ready = true;
  tree_.listViewport({float(session.area.x), float(session.area.y), float(session.area.width),
                      float(session.area.height)});
  notify();
  session.work += 2;
  executor_.spawn(render());
  executor_.spawn(input());
}
base::Task ComboPopup::input() {
  Work held(*this);
  auto &session = *session_;
  std::vector<window::Event> events;
  while (session.running && co_await session.window.input(events)) {
    if (!session.running) {
      break;
    }
    for (auto event : events) {
      if (event.kind == window::Input::kClose || event.kind == window::Input::kUnfocused ||
          event.kind == window::Input::kReset) {
        tree_.cancel();
        dismiss();
        break;
      }
      event.x += session.area.x;
      event.y += session.area.y;
      if (session.input.accept(tree_, event)) {
        notify();
      }
      if (!session.running) {
        break;
      }
    }
    if (session.running && tree_.repeating() && !session.repeatHeld) {
      session.timer.set(kSystemCallTimerRelative, ScrollBar::kRepeatDelay);
      if (!session.repeatWaiting) {
        session.repeatWaiting = true;
        ++session.work;
        executor_.spawn(repeat());
      }
    }
    session.repeatHeld = tree_.repeating();
  }
  dismiss();
}
base::Task ComboPopup::repeat() {
  Work held(*this);
  auto &session = *session_;
  while (session.running && tree_.repeating()) {
    auto status = co_await base::Awaitable(executor_, session.timer.handle());
    if (!session.running || status != SystemCallError::kSuccess || !tree_.repeating()) {
      break;
    }
    if (tree_.repeat()) {
      notify();
    }
    session.timer.set(kSystemCallTimerRelative, ScrollBar::kRepeatInterval);
  }
  session.repeatWaiting = false;
}
base::Task ComboPopup::render() {
  Work held(*this);
  auto &session = *session_;
  while (session.running) {
    co_await session;
    if (!session.running) {
      break;
    }
    session.dirty = false;
    auto frame = co_await session.window.acquire();
    if (!session.running || !frame.valid()) {
      break;
    }
    auto config = frame.configuration();
    session.area.width = config.width;
    session.area.height = config.height;
    tree_.listViewport(
        {float(session.area.x), float(session.area.y), float(config.width), float(config.height)});
    auto surface = frame.surface();
    {
      auto raster =
          drawing::wrapRaster({surface.pixels, surface.width, surface.height, surface.stride});
      if (!raster || !paint_(*raster->getCanvas(), tree_, config)) {
        break;
      }
    }
    window::Rectangle damage{0, 0, surface.width, surface.height};
    auto outcome = co_await session.window.commit(std::move(frame), &damage, 1);
    if (outcome == window::CommitResult::kReconfigured) {
      session.wake();
    } else if (outcome != window::CommitResult::kPresented) {
      break;
    }
  }
  dismiss();
}
} // namespace desktop::ui
