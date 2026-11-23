#include <base/timer.h>
#include <cmath>
#include <drawing/raster.h>
#include <pointer.capnp.h>
#include <ui/paint.h>
#include <ui/popup.h>
#include <utility>

namespace desktop::ui {
struct TooltipPopup::Session {
  base::Executor &executor;
  window::Window window;
  base::Timer timer = base::Timer::create();
  Tip tip;
  Rect size;
  unsigned work = 1;
  bool running = true, dirty = true;
  std::coroutine_handle<> waiter;
  Session(base::Executor &executor, Tip tip, Rect size)
      : executor(executor), window(executor), tip(std::move(tip)), size(size) {}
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
  auto tip = inside_ ? tree_.tipAt(x_, y_) : std::nullopt;
  Id pointed = tip ? tip->target : Id{};
  if (pointed != suppressed_) {
    suppressed_.clear();
  }
  target_ = pointed == suppressed_ ? Id{} : pointed;
  if (session_) {
    const auto &shown = session_->tip;
    const auto &anchor = shown.anchor;
    if (target_ != shown.target || !tip || tip->inPlace != shown.inPlace ||
        anchor.x != tip->anchor.x || anchor.y != tip->anchor.y ||
        anchor.width != tip->anchor.width || anchor.height != tip->anchor.height) {
      close();
    } else if (session_->running) {
      auto size = size_(*tip);
      if (size.width > session_->size.width || size.height > session_->size.height ||
          (tip->inPlace && size.width != session_->size.width)) {
        close();
      } else {
        // New text, or the same, whose look an appearance change may have changed.
        session_->tip.text = tip->text;
        session_->wake();
      }
    }
    return;
  }
  if (!target_.empty() && tip) {
    auto size = size_(*tip);
    session_ = std::make_unique<Session>(executor_, std::move(*tip), size);
    executor_.spawn(open());
  }
}
base::Task TooltipPopup::open() {
  Work held(*this);
  auto &session = *session_;
  if (!session.running) {
    co_return;
  }
  // A tip in place shows at once, as the pointer reaches the text it shows whole.
  if (!session.tip.inPlace) {
    session.timer.setAfter(std::chrono::microseconds(kDelay));
    auto elapsed = co_await base::Awaitable(executor_, session.timer.handle());
    if (!session.running || elapsed != SystemCallError::kSuccess) {
      co_return;
    }
  }
  auto b = session.tip.anchor;
  auto width = static_cast<uint32_t>(std::ceil(session.size.width));
  auto height = static_cast<uint32_t>(std::ceil(session.size.height));
  // Below the element, four units clear of it; or in place, its top left corner where its anchor
  // of no height is.
  window::PopupArea anchor{
      static_cast<int32_t>(std::floor(b.x)), static_cast<int32_t>(std::floor(b.y)),
      static_cast<uint32_t>(std::ceil(b.width)), static_cast<uint32_t>(std::ceil(b.height)) + 4};
  if (session.tip.inPlace) {
    auto corner = inPlaceTipCorner(session.tip);
    anchor = {static_cast<int32_t>(corner.x), static_cast<int32_t>(corner.y), width, 0};
  }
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
      if (!raster || !paint_(*raster->getCanvas(), session.tip, frame.configuration())) {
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
} // namespace desktop::ui
