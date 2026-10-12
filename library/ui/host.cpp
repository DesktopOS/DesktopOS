#include <algorithm>
#include <base/log.h>
#include <base/trace.h>
#include <cmath>
#include <drawing/raster.h>
#include <keyboard.capnp.h>
#include <ui/host.h>
#include <unordered_set>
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
// Waits for a frame to be presented, which lays out the anchors popups are placed by.
struct WindowHost::Presented {
  WindowHost &host;
  bool await_ready() const { return host.frames_ > 0 || !host.running_; }
  void await_suspend(std::coroutine_handle<> next) { host.presentWaiters_.push_back(next); }
  void await_resume() const {}
};
// A declared popup and the host showing it. The popup keeps the latest declaration's settings, but
// not its content, which goes to the host.
struct WindowHost::Session {
  Id anchor;
  Popup popup;
  std::unique_ptr<WindowHost> host;
  bool opening = true, closing = false;
};
struct WindowHost::Declared {
  Id anchor;
  Popup popup;
};

WindowHost::WindowHost(base::Executor &executor, std::function<Element()> view, Fonts &fonts,
                       const Pictures &pictures, const Colors &colors, Options options)
    : WindowHost(executor, std::move(view), fonts, pictures, colors, std::move(options), nullptr) {}
WindowHost::WindowHost(base::Executor &executor, std::function<Element()> view, Fonts &fonts,
                       const Pictures &pictures, const Colors &colors, Options options,
                       WindowHost *parent)
    : executor_(executor), view_(std::move(view)), fonts_(fonts), pictures_(pictures),
      colors_(colors), options_(std::move(options)), parent_(parent), window_(executor),
      popup_(
          executor, window_, tree_,
          [this](SkCanvas &canvas, const Tree &shown, const window::Configuration &config) {
            auto *faces = fonts_.at(config.scale);
            return faces && (shown.root().element.role() == Role::Menu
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
  if (!apply(parent_ ? std::move(*content_) : view_())) {
    return false;
  }
  content_.reset();
  repeatTimer_ = base::Timer::create();
  work_ += 3;
  executor_.spawn(render());
  executor_.spawn(input());
  executor_.spawn(configure());
  return true;
}

// A popup's content comes from the declaration that declares it, so every rebuild starts there.
void WindowHost::invalidate() {
  if (parent_) {
    parent_->invalidate();
    return;
  }
  if (running_ && started_) {
    base::TraceScope span(TraceCategory::kUi, "ui rebuild");
    apply(view_());
  }
}

// Work perform ran has finished: what it changed is drawn, and it no longer keeps the host busy.
void WindowHost::performed() {
  invalidate();
  --work_;
  checkIdle();
}

// Updates the tree from a declaration, takes the popups it declares off its nodes, and brings the
// popups' hosts into line with them.
bool WindowHost::apply(Element root) {
  std::unordered_set<Id> ids;
  bool unique = true;
  auto check = [&](auto &&self, const Element &element) -> void {
    for (const auto &popup : element.popups) {
      unique = unique && !popup.id.empty() && ids.insert(popup.id).second;
    }
    for (const auto &child : element.children) {
      self(self, child);
    }
  };
  check(check, root);
  bool updated = false;
  {
    base::TraceScope span(TraceCategory::kUi, "ui update");
    updated = unique && tree_.update(std::move(root));
  }
  if (!updated) {
    end(End::Failed, "the declaration is invalid");
    return false;
  }
  // Each popup hangs from its element's node, which names it by path.
  std::vector<Declared> declared;
  tree_.each([&](Node &node) {
    for (auto &popup : node.element.popups) {
      declared.push_back({node.id, std::move(popup)});
    }
    node.element.popups.clear();
  });
  popup_.refresh();
  dirty_ = true;
  if (waiter_) {
    executor_.ready(std::exchange(waiter_, {}));
  }
  reconcile(std::move(declared));
  return true;
}

// A popup's declaration, from its parent's rebuild: kept until the popup starts, then applied.
void WindowHost::offer(Element content) {
  if (!started_) {
    content_ = std::make_unique<Element>(std::move(content));
  } else if (running_) {
    apply(std::move(content));
  }
}

void WindowHost::reconcile(std::vector<Declared> declared) {
  auto named = [&](const Id &id) -> Declared * {
    for (auto &entry : declared) {
      if (entry.popup.id == id) {
        return &entry;
      }
    }
    return nullptr;
  };

  // Close what the declaration left out, or now shows another way.
  for (auto &session : sessions_) {
    auto *entry = named(session->popup.id);
    if (!entry || entry->popup.kind != session->popup.kind) {
      closePopup(*session);
    }
  }
  std::erase_if(dismissed_, [&](const Id &id) { return !named(id); });

  for (auto &entry : declared) {
    auto content = std::move(entry.popup.content);
    auto shown = std::find_if(sessions_.begin(), sessions_.end(), [&](const auto &session) {
      return !session->closing && session->popup.id == entry.popup.id;
    });
    if (shown != sessions_.end()) {
      (*shown)->anchor = std::move(entry.anchor);
      (*shown)->popup = std::move(entry.popup);
      (*shown)->host->offer(std::move(content));
      continue;
    }
    if (!running_ ||
        std::find(dismissed_.begin(), dismissed_.end(), entry.popup.id) != dismissed_.end()) {
      continue;
    }

    auto &session = *sessions_.emplace_back(std::make_unique<Session>());
    session.anchor = std::move(entry.anchor);
    session.popup = std::move(entry.popup);
    Options options;
    options.name = session.popup.title.empty() ? session.popup.id : session.popup.title;
    options.padding = session.popup.padding;
    // Losing focus dismisses an anchored popup, as a press elsewhere does through the focus it
    // moves. A dialog stays until it is answered or closed.
    options.intercept = [this, &session](const window::Event &event) {
      auto escape = session.popup.escape && event.kind == window::Input::kKey &&
                    event.key == static_cast<uint16_t>(::Key::ESCAPE) &&
                    event.keyAction != static_cast<uint8_t>(::KeyAction::RELEASE);
      if (escape ||
          (event.kind == window::Input::kUnfocused && session.popup.kind == PopupKind::Anchored)) {
        dismissPopup(session);
        return true;
      }
      return false;
    };
    options.ended = [this, &session](End) { dismissPopup(session); };
    options.decorate = [&session](SkCanvas &canvas, Faces &faces,
                                  const window::Configuration &configuration) {
      if (session.popup.decorate) {
        session.popup.decorate(canvas, faces, configuration);
      }
    };
    options.presented = [&session] {
      if (session.popup.presented) {
        session.popup.presented();
      }
    };
    session.host = std::unique_ptr<WindowHost>(
        new WindowHost(executor_, {}, fonts_, pictures_, colors_, std::move(options), this));
    session.host->offer(std::move(content));
    ++work_;
    executor_.spawn(openPopup(session));
  }
  quiet();
}

// Stops a popup's host and releases it once it drains. One still opening is released by its open.
void WindowHost::closePopup(Session &session) {
  if (session.closing) {
    return;
  }
  session.closing = true;
  session.host->stop();
  if (!session.opening) {
    ++work_;
    executor_.spawn(releasePopup(session));
  }
}

// The person or the compositor closed a popup. It stays closed until a declaration leaves it out.
void WindowHost::dismissPopup(Session &session) {
  if (session.closing) {
    return;
  }
  dismissed_.push_back(session.popup.id);
  auto dismissed = session.popup.dismissed;
  closePopup(session);
  dismissed.invoke();
  invalidate();
}

void WindowHost::forget(Session &session) {
  std::erase_if(sessions_, [&](const auto &held) { return held.get() == &session; });
}

base::Task WindowHost::openPopup(Session &session) {
  Work held(*this);
  co_await Presented{*this};
  auto &popup = session.popup;
  auto &shown = *session.host;
  bool opened = false;
  if (running_ && !session.closing) {
    auto width = static_cast<uint32_t>(std::ceil(popup.width));
    auto height = static_cast<uint32_t>(std::ceil(popup.height));
    if (popup.kind == PopupKind::Dialog) {
      opened = co_await window_.openDialog(shown.window(), popup.title.c_str());
      if (opened && !session.closing) {
        opened = co_await shown.window().setSize(width, height);
      }
    } else {
      Rect anchor;
      if (const auto *node = tree_.find(session.anchor)) {
        anchor = node->bounds;
      }
      float x = popup.align == PopupAlign::Start ? anchor.x
                : popup.align == PopupAlign::End
                    ? anchor.x + anchor.width - popup.width
                    : std::round(anchor.x + (anchor.width - popup.width) / 2);
      auto window = static_cast<float>(window_.configuration().height);
      window::PopupArea area{static_cast<int32_t>(x),
                             static_cast<int32_t>(popup.belowWindow ? 0 : anchor.y), width,
                             static_cast<uint32_t>(popup.belowWindow ? window : anchor.height)};
      popup_.popupTrigger(session.anchor);
      opened = co_await window_.openPopup(shown.window(), area, width, height);
    }
  }
  session.opening = false;

  // Closed while it was opening, or never opened. Nothing has started, so it goes at once.
  if (!opened || session.closing || !running_) {
    auto failed = !opened && !session.closing && running_;
    auto action = failed ? (popup.failed.valid() ? popup.failed : popup.dismissed) : Action{};
    if (failed) {
      base::logWarning("The %s popup could not be opened.", popup.id.c_str());
      dismissed_.push_back(popup.id);
    }
    shown.stop();
    shown.close();
    forget(session);
    if (failed) {
      action.invoke();
      invalidate();
    }
    co_return;
  }
  if (shown.start() && popup.focus) {
    shown.tree().key(Key::Tab);
  }
}

base::Task WindowHost::releasePopup(Session &session) {
  Work held(*this);
  co_await session.host->drain();
  session.host->close();
  forget(session);
  quiet();
}

WindowHost *WindowHost::popup(const Id &id) {
  for (auto &session : sessions_) {
    if (!session->closing && !session->opening && session->popup.id == id) {
      return session->host.get();
    }
  }
  return nullptr;
}

void WindowHost::stop() {
  if (!running_) {
    return;
  }
  running_ = false;
  for (auto &session : sessions_) {
    closePopup(*session);
  }
  popup_.stop();
  if (tooltip_) {
    tooltip_->stop();
  }
  window_.stop();
  repeatTimer_.close();
  if (waiter_) {
    executor_.ready(std::exchange(waiter_, {}));
  }
  for (auto next : std::exchange(presentWaiters_, {})) {
    executor_.ready(next);
  }
  checkIdle();
}

bool WindowHost::idle() const {
  return work_ == 0 && sessions_.empty() && popup_.idle() && (!tooltip_ || tooltip_->idle());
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

// A tooltip gives way to this window's popups, declared or hosted.
void WindowHost::quiet() {
  if (tooltip_ && (!sessions_.empty() || !popup_.idle())) {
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
    {
      base::TraceScope span(TraceCategory::kUi, "ui layout");
      tree_.layout(configuration.width,
                   std::max(0.0f, static_cast<float>(configuration.height) - options_.footer),
                   options_.padding);
    }
    popup_.refresh();
    if (tooltip_) {
      tooltip_->refresh();
      quiet();
    }
    dirty_ = false;
    auto surface = frame.surface();
    Damage::Decorate decorate;
    if (options_.decorate) {
      decorate = [&](SkCanvas &canvas) { options_.decorate(canvas, *faces, configuration); };
    }

    // Only the pixels that changed since the last frame are damaged, and only those and what this
    // buffer missed of the frames since it was shown are drawn.
    SkRegion changed, stale;
    {
      base::TraceScope span(TraceCategory::kUi, "ui damage");
      changed = damage_.changed(tree_, *faces, pictures_, colors_, static_cast<int>(surface.width),
                                static_cast<int>(surface.height), decorate);
      stale = damage_.stale(changed, frame.age());
    }
    if (!stale.isEmpty()) {
      base::TraceScope span(TraceCategory::kUi, "ui paint");
      auto raster =
          drawing::wrapRaster({surface.pixels, surface.width, surface.height, surface.stride});
      if (!raster) {
        end(End::Failed, "a frame could not be painted");
        break;
      }
      auto &canvas = *raster->getCanvas();
      canvas.clipRegion(stale);
      if (!paint(canvas, tree_, *faces, pictures_, colors_)) {
        end(End::Failed, "a frame could not be painted");
        break;
      }
      if (decorate) {
        decorate(canvas);
      }
    }
    // Many small rectangles cost the compositor more than the one around them.
    std::vector<window::Rectangle> damage;
    for (SkRegion::Iterator part(changed); !part.done(); part.next()) {
      const auto &r = part.rect();
      damage.push_back({static_cast<uint32_t>(r.x()), static_cast<uint32_t>(r.y()),
                        static_cast<uint32_t>(r.width()), static_cast<uint32_t>(r.height())});
    }
    if (damage.size() > kDamageRectangles) {
      const auto &r = changed.getBounds();
      damage.assign(1, {static_cast<uint32_t>(r.x()), static_cast<uint32_t>(r.y()),
                        static_cast<uint32_t>(r.width()), static_cast<uint32_t>(r.height())});
    }
    base::traceCounter(TraceCategory::kUi, "ui damaged rectangles", damage.size());
    auto committing = base::traceAsyncBegin(TraceCategory::kUi, "ui commit");
    auto outcome = co_await window_.commit(std::move(frame), damage.data(), damage.size());
    base::traceAsyncEnd(TraceCategory::kUi, "ui commit", committing);
    if (!running_) {
      break;
    }
    if (outcome == window::CommitResult::kReconfigured) {
      damage_.reset();
      invalidate();
      continue;
    }
    if (outcome != window::CommitResult::kPresented) {
      end(End::Failed, "a frame could not be presented");
      break;
    }
    damage_.presented(std::move(changed));
    ++frames_;
    for (auto next : std::exchange(presentWaiters_, {})) {
      executor_.ready(next);
    }
    if (options_.presented) {
      options_.presented();
    }
  }
}
} // namespace desktop::ui
