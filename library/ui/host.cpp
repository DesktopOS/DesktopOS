#include "automating.h"

#include <algorithm>
#include <atomic>
#include <base/clock.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/trace.h>
#include <cmath>
#include <drawing/raster.h>
#include <icons/cursors.h>
#include <keyboard.capnp.h>
#include <open.rpc.h>
#include <ui/control.h>
#include <ui/host.h>
#include <ui/image.h>
#include <unordered_set>
#include <utility>

namespace desktop::ui {
namespace {
// The hosts made so far, which numbers each (WindowHost::serial_).
std::atomic<uint64_t> hosts{0};

// Whether a key nothing in a window took closes it, as its close button does: Super+W, which closes
// a tab or a document first where the window has a command for that. Held down, it closes one.
bool closes(const ChordPress &pressed) {
  return !pressed.repeat && pressed.chord == Chord{.character = "w", .super = true};
}

// Whether a popup is what interrupts a person, which stays wherever the focus goes.
bool toast(const Popup &popup) {
  return popup.kind == PopupKind::Hud &&
         (popup.place == HudPlace::Toast || popup.place == HudPlace::LockedToast);
}

} // namespace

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
// A drag's icon: a window the compositor shows under the pointer while the drag lasts, which this
// host draws what the dragging control asked for in, translucent.
struct WindowHost::DragIcon {
  explicit DragIcon(base::Executor &executor) : window(executor) {}
  window::Window window;
  bool running = true;
};
struct WindowHost::Changed {
  WindowHost &host;
  bool await_ready() const { return (host.dirty_ && !host.held_) || !host.running_; }
  void await_suspend(std::coroutine_handle<> next) { host.waiter_ = next; }
  void await_resume() const {}
};
// A popup and the host showing it: a declared popup, which keeps the latest declaration's settings
// but not its content, which goes to the host; or the tree's overlay, where its control asked for
// it to be shown.
struct WindowHost::Session {
  Id anchor;
  Popup popup;
  std::unique_ptr<WindowHost> host;
  bool opening = true, closing = false;
  bool overlay = false;
  Control::OverlayPopup request;

  // The colors a popup with its own is drawn in, which its host refers to, so a later declaration's
  // are copied in rather than replacing the object.
  Colors colors;

  // The size a HUD surface or a fitted dialog was last given and whether a resize is being sent,
  // the caption a dialog was last given and whether a new one is being sent, whether a modeless
  // dialog was last asked to be fullscreen and whether that is being sent, and the release waiting
  // for them all to finish before the session goes. Whether its configuration last said it was
  // fullscreen, which the owner hears of as it changes.
  float width = 0, height = 0;
  bool resizing = false;
  std::string title;
  bool retitling = false;
  bool fullscreen = false, fullscreening = false, configuredFull = false;
  std::coroutine_handle<> resized;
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
      serial_(++hosts), automating_(std::make_unique<Automating>(*this)) {
  if (options_.tooltips) {
    tooltip_ = std::make_unique<TooltipPopup>(
        executor, window_, tree_,
        [this](const Tip &tip) {
          auto *faces = fonts_.at(window_.configuration().scale);
          if (!faces) {
            return Rect{};
          }
          return tip.inPlace ? inPlaceTipSize(tip, *faces) : tooltipSize(tip.text, *faces);
        },
        [this](SkCanvas &canvas, const Tip &tip, const window::Configuration &config) {
          auto *faces = fonts_.at(config.scale);
          if (!faces) {
            return false;
          }
          Rect area{0, 0, float(config.width), float(config.height)};
          if (tip.inPlace) {
            paintInPlaceTip(canvas, tip, area, *faces, colors_);
          } else {
            paintTooltip(canvas, tip.text, area, *faces, colors_);
          }
          return true;
        },
        [this] { checkIdle(); });
  }
}
WindowHost::~WindowHost() = default;

bool WindowHost::start() {
  if (!running_ || started_) {
    return false;
  }
  started_ = true;
  // A popup showing its parent's overlay draws it and passes input back.
  if (showsOverlay_) {
    work_ += 3;
    executor_.spawn(render());
    executor_.spawn(forward());
    executor_.spawn(configure());
    return true;
  }
  if (options_.commands) {
    options_.commands->refresh();
    exported_.emplace(*options_.commands);
    // A command run from anywhere, its keys, the window's menu or the launcher, is shown, and what
    // the commands are now is told to the compositor.
    options_.commands->watch(lifetime_.token(), [this](Commands::Heard heard) {
      if (heard == Commands::Heard::kRan) {
        invalidate();
      } else {
        exportCommands();
      }
    });
  }
  if (!apply(parent_ ? std::move(*content_) : view_())) {
    return false;
  }
  content_.reset();
  repeatTimer_ = base::Timer::create();
  work_ += 3;
  executor_.spawn(render());
  executor_.spawn(input());
  executor_.spawn(configure());
  exportCommands();
  tellStatus();
  tellRestore();
  if (options_.automation) {
    ++work_;
    executor_.spawn(offerAutomation());
  }
  return true;
}

// Tells the compositor what the commands are now, from one coroutine at a time, which the host's
// idle waits for.
void WindowHost::exportCommands() {
  if (!running_ || !started_ || exporting_ || !exported_ || !exported_->pending()) {
    return;
  }
  exporting_ = true;
  ++work_;
  executor_.spawn(exporting());
}

base::Task WindowHost::exporting() {
  Work held(*this);
  while (running_ && exported_->pending()) {
    (void)co_await exported_->send(window_);
  }
  exporting_ = false;
}

void WindowHost::setStatus(window::Status status) {
  if (status == status_) {
    return;
  }
  status_ = std::move(status);
  statusPending_ = true;
  tellStatus();
}

// Tells the compositor the latest status, from one coroutine at a time, as exportCommands does.
void WindowHost::tellStatus() {
  if (!running_ || !started_ || !statusPending_ || tellingStatus_) {
    return;
  }
  tellingStatus_ = true;
  ++work_;
  executor_.spawn(tellingStatus());
}

base::Task WindowHost::tellingStatus() {
  Work held(*this);
  while (running_ && std::exchange(statusPending_, false)) {
    auto told = status_;
    auto shown = co_await window_.setStatus(told);
    if (shown == window::StatusState::kNone && status_ == told) {
      status_ = {};
    }
  }
  tellingStatus_ = false;
}

void WindowHost::setRestore(window::Restore restore) {
  if (restore == restore_) {
    return;
  }
  restore_ = std::move(restore);
  restorePending_ = true;
  tellRestore();
}

// Tells the compositor how the window is restored, as tellStatus does its status.
void WindowHost::tellRestore() {
  if (!running_ || !started_ || !restorePending_ || tellingRestore_) {
    return;
  }
  tellingRestore_ = true;
  ++work_;
  executor_.spawn(tellingRestore());
}

base::Task WindowHost::tellingRestore() {
  Work held(*this);
  while (running_ && std::exchange(restorePending_, false)) {
    (void)co_await window_.setRestore(*restore_);
  }
  tellingRestore_ = false;
}

// A popup's content comes from the declaration that declares it, so every rebuild starts there.
void WindowHost::invalidate() {
  if (parent_) {
    parent_->invalidate();
    return;
  }
  if (running_ && started_) {
    base::TraceScope span(TraceCategory::kUi, "ui rebuild");
    auto focus = tree_.focus();
    if (options_.commands) {
      options_.commands->refresh();
    }
    apply(view_());
    // What has the keyboard decides which commands are enabled, and the declaration may have moved
    // it, as a name being edited does once it goes.
    if (options_.commands && tree_.focus() != focus) {
      options_.commands->refresh();
    }
  }
}

// Work perform ran has finished: what it changed is drawn, and it no longer keeps the host busy.
void WindowHost::performed() {
  invalidate();
  --performing_;
  automating_->settled();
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
  ++generation_;
  automating_->changed();
  // Each popup hangs from its element's node, which names it by path.
  std::vector<Declared> declared;
  tree_.each([&](Node &node) {
    for (auto &popup : node.element.popups) {
      declared.push_back({node.id, std::move(popup)});
    }
    node.element.popups.clear();
  });
  redraw();
  reconcile(std::move(declared));
  syncOverlay();
  // An edit asked for outside this window's input, as through Tree::act, is carried out too.
  edited();
  if (input_.clipboardPending()) {
    ++work_;
    executor_.spawn(clipboard());
  }
  return true;
}

base::Task WindowHost::clipboard() {
  Work held(*this);
  if (co_await input_.clipboard(tree_, window_)) {
    invalidate();
  }
}

void WindowHost::plumbIfAsked() {
  if (input_.plumbPending()) {
    ++work_;
    executor_.spawn(plumb(input_.takePlumb()));
  }
}

// Sends a text field's text to the Open service to be opened, as Super+Shift+O asks. A program that
// does not declare `open` is refused the service, which the Loader logs.
base::Task WindowHost::plumb(std::string text) {
  Work held(*this);
  if (text.empty()) {
    co_return;
  }
  auto opened = co_await base::openService(executor_, "open");
  if (!running_) {
    co_return;
  }
  auto status = opened.status();
  if (opened.ok()) {
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client broker(transport);
    transport.start();
    auto request = broker.plumbRequest();
    request.setText(text.c_str());
    if (options_.plumbFolder) {
      request.setFolder(options_.plumbFolder().c_str());
    }
    auto answer = co_await request.send();
    transport.stop();
    status = answer.status();
  }
  if (status != SystemCallError::kSuccess) {
    base::logInfo("%s's text was not opened: %ld.", options_.name.c_str(),
                  static_cast<long>(status));
  }
  if (running_ && options_.plumbed) {
    options_.plumbed(status);
  }
}

void WindowHost::redraw() {
  dirty_ = true;
  if (waiter_ && !held_) {
    executor_.ready(std::exchange(waiter_, {}));
  }
}

void WindowHost::hold() { held_ = true; }

// The declaration is rebuilt here as well as by configure(), which does not hear of a change read
// between two of its waits.
base::Async<bool> WindowHost::release() {
  auto read = co_await window_.refreshConfiguration();
  held_ = false;
  if (running_) {
    invalidate();
    redraw();
  }
  co_return read;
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

  // Close what the declaration left out, or now shows another way. The overlay's popup is not the
  // declaration's.
  for (auto &session : sessions_) {
    if (session->overlay) {
      continue;
    }
    auto *entry = named(session->popup.id);
    if (!entry || entry->popup.kind != session->popup.kind ||
        entry->popup.modeless != session->popup.modeless) {
      closePopup(*session);
    }
  }
  std::erase_if(dismissed_, [&](const Id &id) { return !named(id); });

  // What a dialog sized to what it shows may take: the screen this window is on, as its own
  // configuration gives it, and the cell its tree lays fixed-width text out in.
  Room room;
  {
    const auto &configuration = window_.configuration();
    if (configuration.largestWidth && configuration.largestHeight) {
      room.width = static_cast<float>(configuration.largestWidth);
      room.height = static_cast<float>(configuration.largestHeight);
    }
    room.scale =
        static_cast<float>(configuration.scale ? configuration.scale : window::kUnitScale) /
        static_cast<float>(window::kUnitScale);
    room.cell = tree_.cell();
    room.growth = tree_.textGrowth();
  }

  for (auto &entry : declared) {
    auto shown = std::find_if(sessions_.begin(), sessions_.end(), [&](const auto &session) {
      return !session->closing && !session->overlay && session->popup.id == entry.popup.id;
    });
    if (entry.popup.kind == PopupKind::Dialog && entry.popup.fit) {
      // A dialog a person has resized hears the size they gave it, which it keeps.
      auto fitting = room;
      if (shown != sessions_.end() && !(*shown)->opening) {
        const auto &configuration = (*shown)->host->window().configuration();
        if (configuration.resized && configuration.width && configuration.height) {
          fitting.resized = true;
          fitting.given = {static_cast<float>(configuration.width),
                           static_cast<float>(configuration.height)};
        }
      }
      fitting.tall = [this, &popup = entry.popup](float width) {
        return tree_.tall(popup.content, width, popup.padding);
      };
      auto size = entry.popup.fit(fitting);
      entry.popup.width = size.width;
      entry.popup.height = size.height;
    }
    auto content = std::move(entry.popup.content);
    if (shown != sessions_.end()) {
      auto &session = **shown;
      session.anchor = std::move(entry.anchor);
      session.popup = std::move(entry.popup);
      if (session.popup.colors && *session.popup.colors != session.colors) {
        session.colors = *session.popup.colors;
        session.host->invalidate();
      }
      // Before its content, which is then not drawn at the size it is leaving.
      sizePopup(session);
      session.host->offer(std::move(content));
      if (session.popup.kind == PopupKind::Dialog && !session.opening && !session.retitling &&
          session.popup.title != session.title) {
        session.retitling = true;
        ++work_;
        executor_.spawn(retitlePopup(session));
      }
      refullscreen(session);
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
    options.automation = options_.automation;
    // Losing focus dismisses an anchored popup, as a press elsewhere does through the focus it
    // moves. A dialog stays until it is answered or closed.
    options.intercept = [this, &session](const window::Event &event) {
      auto escape = session.popup.escape && event.kind == window::Input::kKey &&
                    event.key == static_cast<uint16_t>(::Key::ESCAPE) &&
                    event.keyAction != static_cast<uint8_t>(::KeyAction::RELEASE);
      auto transient = session.popup.kind == PopupKind::Anchored ||
                       (session.popup.kind == PopupKind::Hud && session.popup.interactive &&
                        !toast(session.popup));
      if (escape || (event.kind == window::Input::kUnfocused && transient)) {
        dismissPopup(session);
        return true;
      }
      // The owner's own handling, after the dismissals above, which it may not prevent.
      return session.popup.intercept && session.popup.intercept(event);
    };
    options.ended = [this, &session](End) { dismissPopup(session); };
    options.decorate = [&session](SkCanvas &canvas, Faces &faces,
                                  const window::Configuration &configuration) {
      if (session.popup.decorate) {
        session.popup.decorate(canvas, faces, configuration);
      }
    };
    options.presented = [this, &session] {
      // A dialog's frame follows its configuration, which says whether it is fullscreen however
      // that came about, as a person's Super+Enter or focusing another window does.
      auto full = session.host->window().configuration().fullscreen;
      if (full != session.configuredFull) {
        session.configuredFull = full;
        session.fullscreen = full;
        if (session.popup.fullscreened) {
          session.popup.fullscreened(full);
        }
        invalidate();
      }
      if (session.popup.presented) {
        session.popup.presented();
      }
    };
    if (session.popup.colors) {
      session.colors = *session.popup.colors;
    }
    session.host = std::unique_ptr<WindowHost>(
        new WindowHost(executor_, {}, fonts_, pictures_,
                       session.popup.colors ? session.colors : colors_, std::move(options), this));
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
      session.title = popup.title;
      session.width = popup.width;
      session.height = popup.height;
      opened = co_await window_.openDialog(shown.window(), popup.title.c_str(), popup.modeless);
      if (opened && !session.closing) {
        opened = co_await shown.window().setSize(width, height);
      }
    } else if (popup.kind == PopupKind::Hud) {
      session.width = popup.width;
      session.height = popup.height;
      // A press on the element it is declared on that dismisses it is consumed, as for an anchored
      // popup, so the element can close it as well as open it. A passive one is never dismissed so.
      if (popup.interactive && !toast(popup)) {
        trigger_ = session.anchor;
      }
      opened = co_await window_.openHud(
          shown.window(), width, height,
          popup.place == HudPlace::Notification  ? window::HudPlacement::kNotification
          : popup.place == HudPlace::Over        ? window::HudPlacement::kOver
          : popup.place == HudPlace::Toast       ? window::HudPlacement::kToast
          : popup.place == HudPlace::LockedToast ? window::HudPlacement::kLockedToast
          : popup.place == HudPlace::Caret       ? window::HudPlacement::kCaret
                                                 : window::HudPlacement::kLauncher,
          popup.interactive, nullptr, popup.over);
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
      trigger_ = session.anchor;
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
  // Fullscreen from the start, or since it was declared so while it opened.
  refullscreen(session);
  // A declaration while it opened may have changed the size it is to have.
  sizePopup(session);
  // A toast opens without the keyboard, and hears if it is given it.
  if (toast(popup)) {
    shown.ownerFocused_ = false;
    shown.tree_.focusWindow(false);
  }
  if (shown.start()) {
    if (const auto *target = popup.focusOn.empty() ? nullptr : shown.tree().find(popup.focusOn)) {
      shown.tree().focusOn(target->id);
      shown.tree().revealFocus();
    } else if (popup.focus) {
      shown.tree().key(Key::Tab);
    }
    if (popup.selectText) {
      shown.tree().selectAll();
    }
  }
}

// Whether a popup takes a later declaration's size: a HUD surface, and a dialog sized to what it
// shows until a person resizes it.
bool WindowHost::resizes(Session &session) {
  return session.popup.kind == PopupKind::Hud ||
         (session.popup.kind == PopupKind::Dialog && session.popup.fit &&
          !session.host->window().configuration().resized);
}

// Starts giving a popup the size its latest declaration has, if that is not what it was last given.
// It draws nothing until it has it.
void WindowHost::sizePopup(Session &session) {
  if (!resizes(session) || session.opening ||
      (session.popup.width == session.width && session.popup.height == session.height)) {
    return;
  }
  session.host->hold();
  if (!session.resizing) {
    session.resizing = true;
    ++work_;
    executor_.spawn(resizePopup(session));
  }
}

// Gives a popup the size its latest declaration has, until the two agree, then has it draw what is
// declared for the size the compositor gave it, which may change the size again.
base::Task WindowHost::resizePopup(Session &session) {
  Work held(*this);
  auto differs = [&] {
    return !session.closing && running_ && resizes(session) &&
           (session.popup.width != session.width || session.popup.height != session.height);
  };
  do {
    while (differs()) {
      session.width = session.popup.width;
      session.height = session.popup.height;
      if (!co_await session.host->window().setSize(
              static_cast<uint32_t>(std::ceil(session.width)),
              static_cast<uint32_t>(std::ceil(session.height)))) {
        break;
      }
    }
    (void)co_await session.host->release();
  } while (differs());
  session.resizing = false;
  if (session.resized && !session.retitling && !session.fullscreening) {
    executor_.ready(std::exchange(session.resized, {}));
  }
}

// Gives a dialog the caption its latest declaration has, until the two agree.
base::Task WindowHost::retitlePopup(Session &session) {
  Work held(*this);
  while (!session.closing && running_ && session.popup.title != session.title) {
    session.title = session.popup.title;
    if (!co_await session.host->window().setTitle(session.title)) {
      break;
    }
  }
  session.retitling = false;
  if (session.resized && !session.resizing && !session.fullscreening) {
    executor_.ready(std::exchange(session.resized, {}));
  }
}

// Asks for a modeless dialog to enter or leave fullscreen as its latest declaration says, where
// that changed since it was last asked.
void WindowHost::refullscreen(Session &session) {
  if (session.popup.kind != PopupKind::Dialog || !session.popup.modeless || session.opening ||
      session.closing || session.fullscreening || session.popup.fullscreen == session.fullscreen) {
    return;
  }
  session.fullscreening = true;
  ++work_;
  executor_.spawn(fullscreenPopup(session));
}

base::Task WindowHost::fullscreenPopup(Session &session) {
  Work held(*this);
  while (!session.closing && running_ && session.popup.fullscreen != session.fullscreen) {
    session.fullscreen = session.popup.fullscreen;
    if (!co_await session.host->window().setFullscreen(session.fullscreen)) {
      // Refused, as while the owner is not focused: the declaration hears it is not.
      session.fullscreen = session.host->window().configuration().fullscreen;
      if (session.popup.fullscreened && !session.closing) {
        session.popup.fullscreened(session.fullscreen);
        invalidate();
      }
      break;
    }
  }
  session.fullscreening = false;
  if (session.resized && !session.resizing && !session.retitling) {
    executor_.ready(std::exchange(session.resized, {}));
  }
}

base::Task WindowHost::releasePopup(Session &session) {
  Work held(*this);
  co_await session.host->drain();
  struct Resized {
    Session &session;
    bool await_ready() const {
      return !session.resizing && !session.retitling && !session.fullscreening;
    }
    void await_suspend(std::coroutine_handle<> next) { session.resized = next; }
    void await_resume() const {}
  };
  co_await Resized{session};
  session.host->close();
  forget(session);
  quiet();
}

WindowHost *WindowHost::popup(const Id &id) {
  for (auto &session : sessions_) {
    if (!session->closing && !session->opening && !session->overlay && session->popup.id == id) {
      return session->host.get();
    }
  }
  return nullptr;
}

void WindowHost::stop() {
  lifetime_.cancel();
  if (!running_) {
    return;
  }
  running_ = false;
  automating_->stop();
  for (auto &session : sessions_) {
    closePopup(*session);
  }
  tree_.cancel();
  tree_.hostOverlay(false);
  tree_.overlayViewport({});
  if (tooltip_) {
    tooltip_->stop();
  }
  endDragIcon();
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
  return work_ == 0 && sessions_.empty() && (!tooltip_ || tooltip_->idle());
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
  if (tooltip_ && !sessions_.empty()) {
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
      // The compositor has taken the status away, unless the window has said something since.
      if ((event.kind == window::Input::kStatusSeen && window::endsOnceSeen(status_.state)) ||
          (event.kind == window::Input::kStatusAction && event.command.empty() &&
           status_.state == window::StatusState::kCritical)) {
        status_ = {};
      }
      // A command the launcher chose, which rebuilds the declaration as it runs.
      if (exported_ && exported_->accept(event)) {
        if (!running_) {
          co_return;
        }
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
      if (event.kind == window::Input::kFocused || event.kind == window::Input::kUnfocused) {
        ownerFocused_ = event.kind == window::Input::kFocused;
      }
      // A popup showing the overlay takes the focus and the pointer, which closes nothing; the
      // owner taking the focus back is a press outside it, which does.
      bool changed = false;
      if (const auto *shown = overlaySession()) {
        if (event.kind == window::Input::kUnfocused || event.kind == window::Input::kLeave) {
          if (options_.handled) {
            options_.handled(event, false);
          }
          continue;
        }
        if (event.kind == window::Input::kFocused && !shown->opening) {
          changed = tree_.cancel();
        }
      }
      changed = input_.accept(tree_, event, trigger_) || changed;
      // What no control took may be a command's, which rebuilds the declaration as it runs.
      bool taken = false;
      if (const auto &unclaimed = input_.unclaimed(); unclaimed) {
        bool closing = closes(*unclaimed);
        taken = options_.commands && options_.commands->press(*unclaimed);
        if (!running_) {
          co_return;
        }
        if (closing && !taken) {
          window::Event close;
          close.kind = window::Input::kClose;
          if (!options_.intercept || !options_.intercept(close)) {
            end(End::Closed, "");
            co_return;
          }
        }
      }
      if (auto id = input_.unclaimedCommand(); !id.empty() && !taken && options_.commands) {
        options_.commands->run(id);
        if (!running_) {
          co_return;
        }
      }
      edited();
      syncOverlay();
      if (auto out = tree_.takeDrag()) {
        startDrag(std::move(*out));
      }
      if (event.kind == window::Input::kDragEnded || event.kind == window::Input::kReset) {
        endDragIcon();
      }
      if (input_.clipboardPending()) {
        changed = co_await input_.clipboard(tree_, window_) || changed;
        if (!running_) {
          co_return;
        }
      }
      if (input_.dragPending()) {
        changed = co_await input_.drag(tree_, window_) || changed;
        if (!running_) {
          co_return;
        }
      }
      plumbIfAsked();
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

    armRepeat();
    (void)co_await followCursor();
  }
}

base::Async<bool> WindowHost::followCursor() {
  // A refusal leaves the cursor as it was, which is harmless. No pixels hide it. A window starts
  // with the arrow.
  auto wanted = tree_.cursor();
  if (wanted == cursor_ || (cursor_.empty() && wanted == icons::cursors::kArrow)) {
    co_return false;
  }
  cursor_ = wanted;
  if (wanted == kHiddenCursor) {
    (void)co_await window_.setCursorImage({}, 0, 0, 0, 0, window::kUnitScale);
  } else {
    (void)co_await window_.setCursor(wanted);
  }
  co_return true;
}

base::Async<bool> WindowHost::followCaret() {
  // In whole units, around all of it.
  window::Rectangle wanted;
  if (auto caret = tree_.caret()) {
    auto left = std::floor(caret->x), top = std::floor(caret->y);
    wanted = {static_cast<int32_t>(left), static_cast<int32_t>(top),
              static_cast<uint32_t>(std::ceil(caret->x + caret->width) - left),
              static_cast<uint32_t>(std::ceil(caret->y + caret->height) - top)};
  }
  if (wanted == caret_) {
    co_return false;
  }
  caret_ = wanted;
  (void)co_await window_.setCaret(wanted);
  co_return true;
}

void WindowHost::startDrag(DragOut out) {
  if (!running_) {
    tree_.dragEnded();
    return;
  }
  endDragIcon();
  dragIcon_ = std::make_shared<DragIcon>(executor_);
  ++work_;
  executor_.spawn(dragging(dragIcon_, std::move(out)));
}

void WindowHost::endDragIcon() {
  if (dragIcon_) {
    dragIcon_->running = false;
    dragIcon_->window.stop();
    dragIcon_.reset();
  }
}

// The icon is the dragged picture beside its label, on the selection as a selected row's name is,
// at the opacity of a ghost of what is dragged, and its hotspot is where the press was on it.
base::Task WindowHost::dragging(std::shared_ptr<DragIcon> icon, DragOut out) {
  Work held(*this);
  constexpr float kPicture = 16, kGap = 2;
  auto *faces = fonts_.current();
  float label = faces ? std::ceil(faces->measure(out.label)) : 0;
  // A row of a list, as tall as the text makes one.
  const float kHeight = 18 + (faces ? faces->growth() : 0);
  float picture = out.icon == Icon::None ? 0 : kPicture + kGap;
  auto width = static_cast<uint32_t>(
      std::min<float>(window::kMaximumDragIcon, picture + (label > 0 ? label + 4 : 0)));
  auto height = static_cast<uint32_t>(kHeight);
  window::DragIcon size;
  if (width > 0) {
    size = {width, height,
            static_cast<uint32_t>(std::clamp(out.hotspotX, 0.0f, static_cast<float>(width))),
            static_cast<uint32_t>(std::clamp(out.hotspotY, 0.0f, static_cast<float>(height)))};
  }
  auto started = co_await window_.drag(std::move(out.items), std::move(out.files), out.actions,
                                       size, &icon->window);
  if (!started) {
    // Refused, as when the button came up first: the press is simply over.
    if (running_ && tree_.dragEnded()) {
      invalidate();
    }
    icon->window.stop();
    icon->window.close();
    co_return;
  }
  icon->window.setTranslucent(true);
  while (icon->running && icon->window.valid()) {
    auto frame = co_await icon->window.acquire();
    if (!icon->running || !frame.valid()) {
      break;
    }
    auto configuration = frame.configuration();
    auto *sized = fonts_.at(configuration.scale);
    auto surface = frame.surface();
    auto raster = drawing::wrapRaster(
        {surface.pixels, surface.width, surface.height, surface.stride, surface.premultiplied});
    if (!sized || !raster) {
      break;
    }
    auto &canvas = *raster->getCanvas();
    canvas.clear(SK_ColorTRANSPARENT);
    auto scale = static_cast<float>(configuration.scale) / window::kUnitScale;
    canvas.scale(scale, scale);
    canvas.saveLayerAlpha(nullptr, 0xa0);
    Painter painter(canvas, *sized, pictures_, colors_);
    if (const auto *drawn = picture > 0 ? pictures_.of(out.icon) : nullptr) {
      painter.picture(*drawn, {0, (kHeight - kPicture) / 2, kPicture, kPicture}, colors_.text);
    }
    if (label > 0) {
      painter.box({picture, 1, label + 4, kHeight - 2}, colors_.selection);
      painter.text(out.label, picture + 2, 0, kHeight, colors_.selectionText);
    }
    canvas.restore();
    window::Rectangle damage{0, 0, surface.width, surface.height};
    auto outcome = co_await icon->window.commit(std::move(frame), &damage, 1);
    if (outcome == window::CommitResult::kFailed) {
      break;
    }
    // Drawn again only at another size or scale, until the drag ends and stops it.
    if (outcome == window::CommitResult::kPresented && !co_await icon->window.reconfigured()) {
      break;
    }
  }
  icon->window.stop();
  icon->window.close();
}

// A newly held scroll arrow or channel starts the repeat's first, longer delay.
void WindowHost::armRepeat() {
  if (tree_.repeating() && !repeatHeld_) {
    repeatTimer_.setAfter(std::chrono::microseconds(ScrollBar::kRepeatDelay));
    if (!repeatWaiting_) {
      repeatWaiting_ = true;
      ++work_;
      executor_.spawn(repeat());
    }
  }
  repeatHeld_ = tree_.repeating();
}

// An edit the tree asks for, as a text field's context menu does, goes to the clipboard as the
// window's own editing request would.
void WindowHost::edited() {
  if (auto copy = tree_.takeCopy()) {
    input_.copy(std::move(copy->text), copy->keep);
  }
  auto edit = tree_.takeEdit();
  if (!edit) {
    return;
  }
  window::Event event;
  event.kind = *edit == Tree::Edit::Cut    ? window::Input::kCut
               : *edit == Tree::Edit::Copy ? window::Input::kCopy
                                           : window::Input::kPaste;
  input_.accept(tree_, event);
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
      // What a drag held near a table's edge is over moved under it.
      input_.redrag(tree_);
      invalidate();
    }
    if (input_.dragPending()) {
      (void)co_await input_.drag(tree_, window_);
      if (!running_) {
        break;
      }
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
    if (!running_) {
      break;
    }
    if (showsOverlay_) {
      redraw();
    } else {
      tree_.cancel();
      invalidate();
    }
  }
}

base::Async<bool> WindowHost::placeEmbedded() {
  // A surface for each picture laid out here that no window of this host's holds one for: one its
  // owner has just given, or one another host laid out before. Copied, as a layout while this
  // waits replaces the tree's list.
  auto laid = tree_.embedded();
  for (auto &held : laid) {
    if (held->host == serial_ || !held->offer) {
      continue;
    }
    held->host = serial_;
    held->surface = 0;
    held->placed = {};
    held->showing = false;
    auto made = co_await window_.embed();
    if (!running_) {
      co_return false;
    }
    if (made.channel.valid()) {
      held->surface = made.surface;
      embedded_.emplace_back(made.surface, held);
    }
    held->offer(std::move(made.channel));
  }
  for (size_t index = 0; index < embedded_.size();) {
    auto [surface, weak] = embedded_[index];
    auto held = weak.lock();
    auto ours = held && held->host == serial_ && held->surface == surface;
    auto area = ours && held->arranged ? held->area : window::Rectangle{};
    // One whose owner has let it go, or that another host has embedded since, is taken off, if it
    // is still there, and forgotten.
    if (!ours || area != held->placed) {
      auto placed = co_await window_.placeEmbedded(surface, area);
      if (ours && placed) {
        held->placed = area;
      } else {
        embedded_.erase(embedded_.begin() + static_cast<ptrdiff_t>(index));
        continue;
      }
    }
    ++index;
  }
  co_return true;
}

base::Task WindowHost::render() {
  Work held(*this);
  if (showsOverlay_) {
    co_await renderOverlay();
    co_return;
  }
  // The interface draws in the space its output composes in, so a picture keeps colors outside sRGB
  // and the compositor shows the window without converting it. Its own colors are sRGB, which Skia
  // converts as it draws them. Refused, it draws in sRGB, which the window then says nothing of.
  preferred_ = co_await window_.setColor(window::Window::Color::kPreferred);
  bool remeasured = false;
  while (running_) {
    co_await Changed{*this};
    if (!running_) {
      break;
    }
    // A palette with a translucent face draws into translucent buffers, see Colors::faceOpacity, as
    // does a window with surfaces embedded beneath it, which show through where it leaves its
    // pixels transparent; see ui/image.h.
    window_.setTranslucent(colors_.faceOpacity < 0xff || !embedded_.empty());
    // An opaque face makes it opaque but for those holes, which the compositor need draw nothing
    // below.
    window_.setOpaqueAround(colors_.faceOpacity == 0xff);
    if (colors_.backdrop != backdrop_) {
      backdrop_ = colors_.backdrop;
      (void)co_await window_.setBackdrop(backdrop_);
      if (!running_) {
        break;
      }
    }
    auto frame = co_await window_.acquire();
    if (!running_) {
      break;
    }
    // Held since it was asked to draw; release asks again.
    if (held_) {
      continue;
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
    // Buttons are as wide as their labels, measured with the faces the window draws with, whose
    // widths the tree keeps until they are sized again or the window moves to another scale. By
    // scale rather than Fonts::current, which another window at another scale may have moved.
    if (fonts_.generation() != measured_ || configuration.scale != measuredScale_) {
      measured_ = fonts_.generation();
      measuredScale_ = configuration.scale;
      remeasured = true;
      tree_.measure([this, scale = configuration.scale](std::string_view value) {
        auto *sized = fonts_.at(scale);
        return sized ? sized->measure(value) : 0.0f;
      });
      for (auto style : {LabelStyle::Heading, LabelStyle::Tabular, LabelStyle::Display}) {
        tree_.measureStyle(style,
                           [this, style, scale = configuration.scale](std::string_view value) {
                             auto *sized = fonts_.at(scale);
                             return sized ? sized->measure(value, style) : 0.0f;
                           });
      }
      tree_.cell(faces->cell());
      tree_.textGrowth(faces->growth());
    }
    tree_.scale(static_cast<float>(configuration.scale) / static_cast<float>(window::kUnitScale));
    // The layout says where each embedded surface's picture is, if it lays one out.
    for (auto &[surface, embedded] : embedded_) {
      if (auto held = embedded.lock(); held && held->host == serial_) {
        held->arranged = false;
      }
    }
    {
      base::TraceScope span(TraceCategory::kUi, "ui layout");
      // Things move only where the compositor draws in step with the display, on the GPU: the
      // answer to the last commit then said when to have the next in by, but for a display with
      // variable refresh, which shows each frame as it is drawn.
      const bool paced = window_.deadline() != 0 ||
                         configuration.slowestRefreshMillihertz != configuration.refreshMillihertz;
      auto now = std::chrono::duration_cast<std::chrono::microseconds>(
          base::MonotonicClock::now().time_since_epoch());
      tree_.frame(paced ? static_cast<uint64_t>(now.count()) : 0, configuration.width,
                  std::max(0.0f, static_cast<float>(configuration.height) - options_.footer),
                  options_.padding);
    }
    if (tooltip_) {
      tooltip_->refresh();
      quiet();
    }
    dirty_ = false;
    auto surface = frame.surface();
    // A buffer drawn in another space is drawn again whole.
    auto primaries = preferred_ ? configuration.colorPrimaries : display::color::kSrgb;
    if (primaries != drawnPrimaries_) {
      drawnPrimaries_ = primaries;
      damage_.reset();
    }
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
      auto raster = drawing::wrapRaster(
          {surface.pixels, surface.width, surface.height, surface.stride, surface.premultiplied},
          drawing::spaceOf(primaries));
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
      damage.push_back(
          {r.x(), r.y(), static_cast<uint32_t>(r.width()), static_cast<uint32_t>(r.height())});
    }
    if (damage.size() > kDamageRectangles) {
      const auto &r = changed.getBounds();
      damage.assign(
          1, {r.x(), r.y(), static_cast<uint32_t>(r.width()), static_cast<uint32_t>(r.height())});
    }
    base::traceCounter(TraceCategory::kUi, "ui damaged rectangles", damage.size());
    if (!embedded_.empty() || !tree_.embedded().empty()) {
      (void)co_await placeEmbedded();
      if (!running_) {
        break;
      }
    }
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
    // What is moving goes on in another frame, which its commit has waited for the display to take.
    if (tree_.animating()) {
      redraw();
    }
    for (auto next : std::exchange(presentWaiters_, {})) {
      executor_.ready(next);
    }
    // A dialog sized to what it shows was sized by the widths and rows text had before.
    if (std::exchange(remeasured, false) && std::ranges::any_of(sessions_, [](const auto &session) {
          return !session->closing && session->popup.fit;
        })) {
      invalidate();
    }
    if (options_.presented) {
      options_.presented();
    }
    // A declaration rebuilt without input may want another cursor, as one hiding it does. The caret
    // moves only with what is drawn.
    (void)co_await followCursor();
    if (!running_) {
      break;
    }
    (void)co_await followCaret();
    if (!running_) {
      break;
    }
  }
}
} // namespace desktop::ui

namespace desktop::ui {
// The overlay's popup, unless it is closing.
WindowHost::Session *WindowHost::overlaySession() {
  for (auto &session : sessions_) {
    if (session->overlay && !session->closing) {
      return session.get();
    }
  }
  return nullptr;
}

// Shows the tree's overlay in a popup while its control asks for one, closing the popup when the
// overlay closes or another opens.
void WindowHost::syncOverlay() {
  if (showsOverlay_) {
    return;
  }
  const auto *open = tree_.overlay().empty() ? nullptr : tree_.find(tree_.overlay());
  std::optional<Control::OverlayPopup> wanted;
  if (open && open->element.control) {
    wanted = open->element.control->overlayPopup(tree_, *open);
  }
  auto *shown = overlaySession();
  if (shown && (!wanted || shown->anchor != tree_.overlay())) {
    closeOverlay(*shown);
    shown = nullptr;
  }
  if (shown) {
    shown->host->redraw();
    return;
  }
  if (!wanted || !running_ || !started_) {
    return;
  }
  tree_.hostOverlay(true);
  trigger_ = wanted->toggles ? tree_.overlay() : Id{};
  auto &session = *sessions_.emplace_back(std::make_unique<Session>());
  session.overlay = true;
  session.anchor = tree_.overlay();
  session.request = *wanted;
  // It shows this tree's overlay, whose controls this host's automation reaches, and has none of
  // its own.
  Options options;
  options.name = options_.name + " popup";
  options.automation = false;
  session.host = std::unique_ptr<WindowHost>(
      new WindowHost(executor_, {}, fonts_, pictures_, colors_, std::move(options), this));
  session.host->showsOverlay_ = true;
  ++work_;
  executor_.spawn(openOverlay(session));
  quiet();
}

// Gives the overlay back to the window, which no popup shows it in now, and closes the popup.
void WindowHost::closeOverlay(Session &session) {
  tree_.overlayViewport({});
  tree_.hostOverlay(false);
  closePopup(session);
}

base::Task WindowHost::openOverlay(Session &session) {
  Work held(*this);
  co_await Presented{*this};
  auto &shown = *session.host;
  bool opened = false;
  if (running_ && !session.closing) {
    const auto &request = session.request;
    window::PopupArea anchor{static_cast<int32_t>(std::floor(request.anchor.x)),
                             static_cast<int32_t>(std::floor(request.anchor.y)),
                             static_cast<uint32_t>(std::ceil(request.anchor.width)),
                             static_cast<uint32_t>(std::ceil(request.anchor.height))};
    opened = co_await window_.openPopup(
        shown.window(), anchor, static_cast<uint32_t>(std::ceil(request.width)),
        static_cast<uint32_t>(std::ceil(request.height)), &shown.placed_);
  }
  session.opening = false;
  if (!opened || session.closing || !running_) {
    // A popup that could not open takes its overlay with it.
    bool failed = !opened && !session.closing && running_;
    shown.stop();
    shown.close();
    forget(session);
    if (failed) {
      base::logWarning("A popup of the %s window could not be opened.", options_.name.c_str());
      tree_.overlayViewport({});
      tree_.hostOverlay(false);
      tree_.cancel();
      invalidate();
    }
    quiet();
    co_return;
  }
  const auto &placed = shown.placed_;
  tree_.overlayViewport({static_cast<float>(placed.x), static_cast<float>(placed.y),
                         static_cast<float>(placed.width), static_cast<float>(placed.height)});
  shown.start();
  invalidate();
}

// The overlay's popup closed, lost the focus or lost its input: the overlay closes too. Where the
// focus went, the owner's last word on it says.
void WindowHost::overlayLost(bool focus) {
  tree_.cancel();
  if (focus) {
    tree_.focusWindow(ownerFocused_);
  }
  syncOverlay();
  invalidate();
}

// Input the overlay's popup passed to the tree.
void WindowHost::overlayInput(bool changed) {
  edited();
  syncOverlay();
  armRepeat();
  if (changed) {
    invalidate();
  }
  if (input_.clipboardPending()) {
    ++work_;
    executor_.spawn(clipboard());
  }
  plumbIfAsked();
}

// A popup showing its parent's overlay passes its input to the parent's tree, in the tree's
// coordinates, through an Input of its own, which keeps this window's modifiers and clicks. The
// window's editing requests go to the parent's, which has the field they edit.
base::Task WindowHost::forward() {
  Work held(*this);
  auto &owner = *parent_;
  std::vector<window::Event> events;
  while (running_) {
    if (!co_await window_.input(events)) {
      if (running_) {
        owner.overlayLost(false);
      }
      co_return;
    }
    for (auto event : events) {
      if (!running_) {
        co_return;
      }
      if (event.kind == window::Input::kClose || event.kind == window::Input::kUnfocused ||
          event.kind == window::Input::kReset) {
        owner.overlayLost(event.kind == window::Input::kUnfocused);
        co_return;
      }
      bool changed = false;
      if (event.kind == window::Input::kCut || event.kind == window::Input::kCopy ||
          event.kind == window::Input::kPaste || event.kind == window::Input::kPlumb) {
        changed = owner.input_.accept(owner.tree_, event);
      } else {
        event.x += placed_.x;
        event.y += placed_.y;
        changed = input_.accept(owner.tree_, event);
        if (const auto &unclaimed = input_.unclaimed(); unclaimed && closes(*unclaimed)) {
          owner.overlayLost(false);
          co_return;
        }
      }
      owner.overlayInput(changed);
    }
  }
}

// Draws the parent's overlay at the area the popup was granted, whole each frame, since it is
// small.
base::Async<bool> WindowHost::renderOverlay() {
  auto &owner = *parent_;
  while (running_) {
    co_await Changed{*this};
    if (!running_) {
      break;
    }
    auto frame = co_await window_.acquire();
    if (!running_ || !frame.valid()) {
      break;
    }
    auto configuration = frame.configuration();
    auto *faces = fonts_.at(configuration.scale);
    if (!faces) {
      break;
    }
    Rect area{static_cast<float>(placed_.x), static_cast<float>(placed_.y),
              static_cast<float>(configuration.width), static_cast<float>(configuration.height)};
    auto current = owner.tree_.overlayArea();
    if (current.x != area.x || current.y != area.y || current.width != area.width ||
        current.height != area.height) {
      owner.tree_.overlayViewport(area);
    }
    dirty_ = false;
    auto surface = frame.surface();
    {
      auto raster =
          drawing::wrapRaster({surface.pixels, surface.width, surface.height, surface.stride});
      if (!raster) {
        break;
      }
      if (!paintOverlay(*raster->getCanvas(), owner.tree_, *faces, pictures_, colors_)) {
        raster->getCanvas()->clear(drawing::opaque(colors_.window));
      }
    }
    window::Rectangle damage{0, 0, surface.width, surface.height};
    auto outcome = co_await window_.commit(std::move(frame), &damage, 1);
    if (!running_) {
      break;
    }
    if (outcome == window::CommitResult::kReconfigured) {
      redraw();
    } else if (outcome != window::CommitResult::kPresented) {
      break;
    }
    ++frames_;
  }
  if (running_) {
    owner.overlayLost(false);
  }
  co_return true;
}
} // namespace desktop::ui
