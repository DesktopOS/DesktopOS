#include <base/timer.h>
#include <cmath>
#include <drawing/raster.h>
#include <pointer.capnp.h>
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
  if (!tree_.pressed().empty() || !tree_.captured().empty() || !tree_.overlay().empty()) {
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
  session.timer.setAfter(std::chrono::microseconds(kDelay));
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

struct ControlPopup::Session {
  base::Executor &executor;
  window::Window window;
  Input input;
  Id combo;
  std::optional<TextTarget> target;
  Tree menu;
  Lifetime lifetime;
  Input editing;
  std::optional<window::Input> command;
  window::PopupArea area;
  float width = 0, height = 0;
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
struct ControlPopup::Work {
  ControlPopup &owner;
  explicit Work(ControlPopup &owner) : owner(owner) {}
  ~Work() {
    if (--owner.session_->work == 0) {
      owner.finish();
    }
  }
};
ControlPopup::ControlPopup(base::Executor &executor, window::Window &parent, Tree &tree,
                           Paint paint, std::function<void()> changed,
                           std::function<void()> idleCallback, Measure measure)
    : executor_(executor), parent_(parent), tree_(tree), paint_(std::move(paint)),
      changed_(std::move(changed)), idleCallback_(std::move(idleCallback)),
      measure_(measure ? std::move(measure)
                       : Measure{[](std::string_view text) { return float(text.size()) * 8; }}) {}
ControlPopup::~ControlPopup() = default;
void ControlPopup::notify() {
  refresh();
  if (changed_) {
    changed_();
  }
}
void ControlPopup::dismiss() {
  context_.reset();
  if (!session_ || !session_->running) {
    return;
  }
  session_->running = false;
  session_->lifetime.cancel();
  window::Event reset;
  reset.kind = window::Input::kReset;
  session_->editing.accept(session_->menu, reset);
  session_->window.stop();
  session_->timer.close();
  session_->wake();
}
void ControlPopup::stop() {
  stopped_ = true;
  tree_.cancel();
  dismiss();
}
void ControlPopup::finish() {
  auto old = std::move(session_);
  old->window.close();
  if (!old->target && ComboBox::opened(tree_) == old->combo) {
    tree_.cancel();
  }
  tree_.listViewport({});
  tree_.hostList(false);
  if (!stopped_) {
    notify();
  }
  if (idle() && drainWaiter_) {
    executor_.ready(std::exchange(drainWaiter_, {}));
  }
  if (idle() && idleCallback_) {
    idleCallback_();
  }
}
base::Async<bool> ControlPopup::drain() {
  stop();
  struct Idle {
    ControlPopup &owner;
    bool await_ready() const { return owner.idle(); }
    void await_suspend(std::coroutine_handle<> next) { owner.drainWaiter_ = next; }
    void await_resume() {}
  };
  co_await Idle{*this};
  co_return true;
}
void ControlPopup::refresh() {
  if (stopped_) {
    return;
  }
  if (session_) {
    if (!session_->running) {
      return;
    }
    if (session_->target ? !tree_.matches(*session_->target)
                         : ComboBox::opened(tree_) != session_->combo) {
      dismiss();
    } else {
      session_->wake();
    }
    return;
  }
  if (context_) {
    if (!tree_.matches(*context_)) {
      context_.reset();
      return;
    }
    session_ = std::make_unique<Session>(executor_, Id{});
    auto &session = *session_;
    session.target = context_;
    session.area = contextAnchor_;
    auto command = [&](window::Input kind) {
      return Action{session.lifetime.token(), [this, kind] { choose(kind); }};
    };
    bool selected = !context_->selected().empty();
    auto menu = ui::menu(
        "text-menu",
        {menuItem("cut", "Cut", command(window::Input::kCut), selected, MenuMark::None, "Super+X"),
         menuItem("copy", "Copy", command(window::Input::kCopy), selected, MenuMark::None,
                  "Super+C"),
         menuItem("paste", "Paste", command(window::Input::kPaste), true, MenuMark::None,
                  "Super+V")},
        {session.lifetime.token(), [this] { dismiss(); }});
    session.width = menuWidth(menu, measure_);
    session.height = menuHeight(menu);
    session.menu.measure(measure_);
    session.menu.update(std::move(menu));
    executor_.spawn(open());
  } else if (!ComboBox::opened(tree_).empty()) {
    popupTrigger_ = ComboBox::opened(tree_);
    session_ = std::make_unique<Session>(executor_, ComboBox::opened(tree_));
    tree_.hostList(true);
    executor_.spawn(open());
  }
}
bool ControlPopup::accept(const window::Event &event) {
  if (stopped_) {
    return false;
  }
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
  if (event.kind == window::Input::kButton &&
      event.button == static_cast<uint16_t>(::Button::RIGHT) &&
      event.buttonAction == static_cast<uint8_t>(::ButtonAction::PRESS)) {
    dismiss();
    parentInput_.accept(tree_, event); // End the left-button multi-click sequence.
    popupTrigger_.clear();
    context_ = tree_.contextText(event.x, event.y);
    contextAnchor_ = {event.x, event.y, 1, 1};
    refresh();
    return context_.has_value();
  }
  if (session_ && session_->target && session_->running) {
    // Reset and new owner input invalidate the captured edit; leave/motion do not move its caret.
    if (event.kind == window::Input::kMotion || event.kind == window::Input::kEnter ||
        (event.kind == window::Input::kButton &&
         event.buttonAction == static_cast<uint8_t>(::ButtonAction::RELEASE))) {
      return false;
    }
    dismiss();
  }
  bool changed = parentInput_.accept(tree_, event, popupTrigger_);
  refresh();
  return changed;
}
base::Task ControlPopup::open() {
  Work held(*this);
  auto &session = *session_;
  if (!session.running) {
    co_return;
  }
  if (session.target) {
    auto opened = co_await parent_.openPopup(session.window, session.area,
                                             static_cast<uint32_t>(session.width),
                                             static_cast<uint32_t>(session.height));
    if (!opened || !session.running || !tree_.matches(*session.target)) {
      dismiss();
      co_return;
    }
    session.ready = true;
    session.work += 2;
    executor_.spawn(render());
    executor_.spawn(input());
    co_return;
  }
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
  if (!opened || !session.running || ComboBox::opened(tree_) != session.combo) {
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
base::Task ControlPopup::input() {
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
        if (session.target) {
          tree_.focusWindow(false);
          notify();
        }
        dismiss();
        break;
      }
      if (session.target) {
        // Menu coordinates are local; the parent's field remains active while this popup owns
        // focus.
        if (session.input.accept(session.menu, event)) {
          session.wake();
        }
        if (event.kind == window::Input::kCopy || event.kind == window::Input::kCut ||
            event.kind == window::Input::kPaste) {
          choose(event.kind);
        }
      } else {
        event.x += session.area.x;
        event.y += session.area.y;
        if (session.input.accept(tree_, event)) {
          notify();
        }
      }
      if (!session.running) {
        break;
      }
    }
    if (session.running && tree_.repeating() && !session.repeatHeld) {
      session.timer.setAfter(std::chrono::microseconds(ScrollBar::kRepeatDelay));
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
void ControlPopup::choose(window::Input kind) {
  if (!session_ || !session_->running || session_->command) {
    return;
  }
  session_->command = kind;
  ++session_->work;
  executor_.spawn(edit());
}
base::Task ControlPopup::edit() {
  Work held(*this);
  auto &session = *session_;
  if (session.running && session.target && tree_.matches(*session.target)) {
    window::Event event;
    event.kind = *session.command;
    session.editing.accept(tree_, event);
    bool changed = co_await session.editing.clipboard(tree_, parent_);
    if (changed) {
      notify();
    }
  }
  dismiss();
}
base::Task ControlPopup::repeat() {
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
    session.timer.setAfter(std::chrono::microseconds(ScrollBar::kRepeatInterval));
  }
  session.repeatWaiting = false;
}
base::Task ControlPopup::render() {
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
    if (session.target) {
      session.menu.layout(config.width, config.height);
    } else {
      session.area.width = config.width;
      session.area.height = config.height;
      tree_.listViewport({float(session.area.x), float(session.area.y), float(config.width),
                          float(config.height)});
    }
    auto surface = frame.surface();
    {
      auto raster =
          drawing::wrapRaster({surface.pixels, surface.width, surface.height, surface.stride});
      if (!raster || !paint_(*raster->getCanvas(), session.target ? session.menu : tree_, config)) {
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
