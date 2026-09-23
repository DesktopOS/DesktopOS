/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Compositor
 *   Desktop Core Program
 **********************************************************/
#include "frame.h"
#include "layout.h"
#include "scene.h"
#include "seat.h"
#include "window-service.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <cmath>
#include <cstdint>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <display.capnp.h>
#include <display.rpc.h>
#include <exception>
#include <font/font.h>
#include <functional>
#include <gpu/native.h>
#include <icons/cursors.h>
#include <icons/window.h>
#include <keyboard.capnp.h>
#include <keyboard.rpc.h>
#include <map>
#include <memory>
#include <pointer.capnp.h>
#include <pointer.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <window.capnp.h>
#include <window.rpc.h>

// What owns the display and decides what the screen is made of. See services/windows.md.
//
// It takes the framebuffer the way the console used to, and hands every client memory of its own to
// draw into instead. The pixels cross no channel in either direction: a client writes to a pageset
// this minted and says which rectangle changed, and this copies that rectangle onto the screen.
//
// **Nothing here uses printf.** This is underneath the console, which is what printf reaches, so a
// line printed from inside it would be a program blocked on a service blocked on it. What it has to
// say it says through the Logger, like every other service.
namespace {

// How dense the screen is taken to be, in 120ths, when settings cannot say. There is nothing to
// ask the device: virtio-gpu negotiates no EDID, so it knows how many pixels it has and nothing
// about how large they are. 240 is two pixels to the logical unit, which is what the schema
// defaults to as well; this constant is only what a broken install falls back on.
constexpr uint32_t kFallbackScale = 240;
constexpr uint32_t kGpuMemoryHost3d = 2;
constexpr uint32_t kGpuBlobMappable = 1;

// system.display, read once at startup and followed for as long as the compositor runs.
//
// Settings spell the scale as a multiplier a person reads and writes -- 2.0 is 200% -- and
// everything below here counts in 120ths of a logical unit, so this is the one place the two meet.
//
// Absent settings files are not a failure: the schema's default is the system's answer. /Home is
// published only once its volume attaches, so a compositor that started first composes at the
// system scale until the watcher finds the user's file there.
class DisplaySettings {
public:
  DisplaySettings() {
    desktop::settings::Diagnostic error;
    store_ = desktop::settings::domain::open({}, "system.display", error);
    if (!store_) {
      desktop::base::logError("Could not read the display settings (%s); composing at %u/120.",
                              error.format().c_str(), kFallbackScale);
      return;
    }
    if (!error.message.empty()) {
      desktop::base::logError("The display settings were not usable (%s); using their defaults.",
                              error.format().c_str());
    }
  }

  // The screen's density in 120ths.
  uint32_t scale() const { return store_ ? scaleOf(store_->get("scale")) : kFallbackScale; }

  // Calls `changed` with the new density whenever the saved scale changes, until this is destroyed.
  void follow(desktop::base::Executor &executor, std::function<void(uint32_t)> changed) {
    if (!store_) {
      return;
    }

    store_->subscribe(
        "scale", [changed = std::move(changed)](std::string_view, const desktop::settings::Value *,
                                                const desktop::settings::Value *after) {
          changed(scaleOf(after));
        });

    watcher_ = std::make_unique<desktop::settings::Watcher>(
        executor, *store_, desktop::settings::Roots{}, "system.display",
        [](const desktop::settings::Diagnostic &error) {
          desktop::base::logError("The display settings were not applied: %s.",
                                  error.format().c_str());
        });
  }

private:
  static uint32_t scaleOf(const desktop::settings::Value *scale) {
    if (scale == nullptr || !scale->isNumber()) {
      return kFallbackScale;
    }
    return static_cast<uint32_t>(std::lround(scale->asNumber() * 120.0));
  }

  std::unique_ptr<desktop::settings::Store> store_;

  // After the store, so that it is destroyed first.
  std::unique_ptr<desktop::settings::Watcher> watcher_;
};

// The font a caption is drawn in. Bold, because that is what Windows 2000 draws one in and what the
// frame's other measurements were taken against.
//
// Named here rather than configured: there is nothing yet that installs a font, and a compositor
// that read the name of one from a file would be a compositor that cannot draw a caption until the
// file says something.
constexpr const char *kTitleFont = "NotoSans-Bold";

// The face for a scale, or null when there is no font to make one from -- which a caller has to
// survive. A compositor that cannot read a font still draws every window, its borders and its
// buttons; what it loses is the words in the caption.
std::unique_ptr<desktop::font::Face> openTitleFace(desktop::font::Font *font, uint32_t scale) {
  if (font == nullptr) {
    return nullptr;
  }

  // The title's size in logical units put through the screen's density, which is the same
  // arithmetic every other measurement in a frame goes through. See Frame::kTitleSize.
  auto pixels = desktop::window::pixelsFor(desktop::compositor::Frame::kTitleSize, scale);
  return font->at(pixels);
}

using desktop::compositor::Chrome;
using desktop::compositor::Delivery;
using desktop::compositor::Layout;
using desktop::compositor::Part;
using desktop::compositor::Placement;
using desktop::compositor::Rectangle;
using desktop::compositor::Scene;
using desktop::compositor::Seat;

using desktop::compositor::WindowService;

// A dragged edge in the output's pixels as a logical coordinate. Signed, because a drag can pull an
// edge past the left or the top of the screen; the layout is what stops it there.
int32_t logicalPoint(int32_t pixels, uint32_t scale) {
  auto magnitude = static_cast<int32_t>(
      desktop::compositor::logicalFor(static_cast<uint32_t>(pixels < 0 ? -pixels : pixels), scale));
  return pixels < 0 ? -magnitude : magnitude;
}

// The screen, and everything on it.
//
// One of these for the program: there is one display, so there is one of these, which is the same
// arrangement the console's Input has for the same reason. What it holds that the two pure classes
// do not is the framebuffer, the device, and the windows as objects rather than as numbers.
class Screen {
public:
  // Both out of line, because a vector of windows cannot be destroyed where WindowService is still
  // only a name. The two reach into each other -- a window commits to the screen and the screen
  // tells a window what to be -- and this is the one place that costs something.
  Screen(desktop::base::Executor &executor, uint32_t scale);
  ~Screen();

  bool attach(desktop::ChannelHandle device);
  void serve(desktop::rpc::Display::Client &display) { display_ = &display; }

  bool valid() const { return pixels_ != nullptr; }
  uint32_t scale() const { return scale_; }
  uint32_t generation() const { return generation_; }

  // A window and its channel, or an invalid handle when one could not be made. The title is what
  // the frame around it says; nothing else reads it.
  desktop::ChannelHandle createWindow(std::string title, ::WindowRole role);

  // Drops the windows whose channels have closed. Swept rather than notified, exactly as the
  // console sweeps its callers -- but a window's server says when its loop has ended, because a
  // client that has gone commits no more frames and so nothing else would ask.
  void reap();

  // Asks a window to close, which is what pressing close on its frame does. What takes it down is
  // the client closing its channel, which reap() sweeps.
  void closeWindow(uint32_t identifier);

  // Asks every window to close and answers how many were asked. See Compositor.closeAll.
  uint32_t closeAllWindows();

  // Which cursor a window's content wants, by name, as Window.setCursor says it. False for a name
  // the Cursors set does not hold. Empty is the arrow.
  bool chooseCursor(uint32_t identifier, std::string_view name);

  Scene &scene() { return scene_; }
  Layout &layout() { return layout_; }

  Rectangle hold(int32_t x, int32_t y, uint32_t width, uint32_t height) const;

  // Takes an overlay's requested rectangle in logical units, holds it inside the screen, records it
  // and lays everything out again. False for a window that is not an overlay, which is what makes
  // setGeometry kNoCall for the other two kinds.
  bool reposition(uint32_t identifier, int32_t &x, int32_t &y, uint32_t &width, uint32_t &height);

  // The most overlays one screen will hold, and how large one is before its client has said.
  static constexpr size_t kMaximumOverlays = 8;
  static constexpr uint32_t kOverlayStartExtent = 1;

  // Says the frame around each window has changed, whether or not the layout did.
  void redecorate();

  // Says the display is a different size now. The windows are laid out again and told.
  bool resize(uint32_t width, uint32_t height, uint32_t stride);

  // Says the screen is a different density now, which is the same work as a new mode of the same
  // pixels: the logical screen changes size, and every window is laid out again and told its scale.
  bool rescale(uint32_t scale);

  // Works out where every window goes, tells the ones whose answer changed, and marks what moved.
  void arrange();

  // What the pointer device counts in, asked of it once at startup.
  void axes(bool absolute, uint32_t width, uint32_t height) { seat_.axes(absolute, width, height); }

  // One report from each device. The cursor is moved here and nowhere else: a driver says what its
  // device said, and where that puts the pointer on this screen is this program's arithmetic.
  void pointer(uint8_t motion, int32_t x, int32_t y, uint16_t button, uint8_t action,
               int32_t scrollVertical, int32_t scrollHorizontal);
  void key(uint16_t code, uint8_t action);

  // Says there is something to put on the screen. One pass runs at a time and it goes round again
  // for whatever arrived while it was waiting, so a second call while one is running is nothing.
  void wake();

  // The window with this identifier, or nothing for one that has gone. Looked up rather than held
  // across a wait: a client can close its channel at any point, and reaping it is what makes a
  // pointer to it stale.
  WindowService *windowFor(uint32_t identifier);

  desktop::base::Executor &executor() { return executor_; }

private:
  // Composites, puts the result on the screen, and answers the commits it carried.
  desktop::base::Task present();

  // Hands each event to the window the seat addressed it to. A window that has gone is one whose
  // events go nowhere, which is what the lookup is for.
  void deliver(std::vector<Delivery> &deliveries);

  // Works out which cursor the pointer shows and gives the scene that picture when it changed. The
  // frame decides on its own chrome, and the client under the pointer on its content. Called after
  // anything that can change either: a pointer report, a layout, a window choosing or going.
  void recursor();

  struct Entry {
    std::unique_ptr<WindowService> service;
    std::unique_ptr<desktop::rpc::Window::Server> server;

    // The cursor this window's content asked for, by name. Empty is the arrow.
    std::string cursor;
  };

  Entry *entryFor(uint32_t identifier);

  desktop::base::Executor &executor_;
  desktop::rpc::Display::Client *display_ = nullptr;

  // The whole of what the display handed out, which is its largest mode rather than its current
  // one. Mapped once and never again: a resize moves the mode within this memory.
  desktop::base::Pageset frame_;
  desktop::base::Vmar mapping_;
  uint32_t *pixels_ = nullptr;
  size_t extent_ = 0;
  uint32_t generation_ = 0;
  uint32_t scale_;

  // The font a caption is drawn in, opened once. The mapping outlives every face made from it, so
  // the two are held together and in this order: a Face reads through the bytes and does not own
  // them.
  std::unique_ptr<desktop::font::Font> font_;
  std::unique_ptr<desktop::font::Face> title_;

  // The pictures the frames are drawn with, opened once. The Scene copies out the icons it wants
  // each time it is attached, so the set only has to last until then.
  std::unique_ptr<desktop::drawing::Icons> windowIcons_;

  // Every cursor in the Cursors set by name, built once: a cursor changes as the pointer crosses an
  // edge, and building its paths each time would be building them on every such crossing. The
  // names are what Window.setCursor accepts.
  std::map<std::string, desktop::drawing::Icon, std::less<>> cursors_;

  // Which of them the scene is showing. Empty until the first recursor().
  std::string shown_;

  // One overlay and where its client put it, in logical units. A vector rather than a map because
  // there are a handful at most and the order is the order they are drawn in.
  struct Overlay {
    uint32_t window = 0;
    Rectangle area;
  };

  // Where an overlay is, or nothing for a window that is not one.
  const Overlay *overlayFor(uint32_t identifier) const;

  Scene scene_;
  Layout layout_;
  Seat seat_;
  std::vector<Entry> windows_;
  std::vector<Overlay> overlays_;
  uint32_t panel_ = 0;
  uint32_t nextWindow_ = 1;
  bool presenting_ = false;

  // What the frames on the screen are currently drawn as. Compared against what the Seat says so
  // that a pointer report which crosses no button redraws no caption.
  desktop::compositor::Pointing drawn_;
};

Screen::Screen(desktop::base::Executor &executor, uint32_t scale)
    : executor_(executor), scale_(scale) {}

// Holds a client's rectangle inside the screen, in logical units: moved first and shrunk only if it
// still will not fit. Moving keeps a menu the size its content measured to, which is what a client
// laid out against; shrinking is the answer only when the screen is smaller than the menu.
Rectangle Screen::hold(int32_t x, int32_t y, uint32_t width, uint32_t height) const {
  auto screenWidth = desktop::compositor::logicalFor(scene_.output().width, scale_);
  auto screenHeight = desktop::compositor::logicalFor(scene_.output().height, scale_);

  width = std::min(width, screenWidth);
  height = std::min(height, screenHeight);

  auto left = std::max(x, 0);
  auto top = std::max(y, 0);
  left = std::min(left, static_cast<int32_t>(screenWidth - width));
  top = std::min(top, static_cast<int32_t>(screenHeight - height));

  return {static_cast<uint32_t>(std::max(left, 0)), static_cast<uint32_t>(std::max(top, 0)), width,
          height};
}

bool Screen::reposition(uint32_t identifier, int32_t &x, int32_t &y, uint32_t &width,
                        uint32_t &height) {
  auto found =
      std::find_if(overlays_.begin(), overlays_.end(),
                   [identifier](const Overlay &overlay) { return overlay.window == identifier; });
  if (found == overlays_.end()) {
    return false;
  }

  found->area = hold(x, y, width, height);
  x = static_cast<int32_t>(found->area.x);
  y = static_cast<int32_t>(found->area.y);
  width = found->area.width;
  height = found->area.height;

  arrange();
  return true;
}

Screen::~Screen() = default;

desktop::ChannelHandle Screen::createWindow(std::string title, ::WindowRole role) {
  auto panel = role == ::WindowRole::PANEL;
  auto overlay = role == ::WindowRole::OVERLAY;

  if (panel && panel_) {
    return {};
  }

  // Bounded so that a client cannot paper the screen with them. Nothing needs more than a menu and
  // the dialog it came from at once, and the number is generous against that.
  if (overlay && (overlays_.size() >= kMaximumOverlays)) {
    return {};
  }

  desktop::base::ChannelPair pair;

  try {
    pair = desktop::base::ChannelRef::create();
  } catch (const std::exception &thrown) {
    desktop::base::logWarning("Could not make a channel for a window: %s.", thrown.what());
    return {};
  }

  auto identifier = nextWindow_++;
  WindowService::Reposition placer;
  if (overlay) {
    placer = [this, identifier](int32_t &x, int32_t &y, uint32_t &width, uint32_t &height) {
      return reposition(identifier, x, y, width, height);
    };
  }

  auto service = std::make_unique<WindowService>(
      scene_, [this] { wake(); }, identifier, std::move(title), std::move(placer),
      [this, identifier](std::string_view name) { return chooseCursor(identifier, name); });
  auto server =
      std::make_unique<desktop::rpc::Window::Server>(executor_, pair.first.handle(), *service);

  // A client that has exited draws no more frames and moves no pointer, so nothing else would ask
  // whether it is still here. The pass that wake() starts is where reaping happens, and it happens
  // there rather than in the callback because the server saying this is a server still running.
  server->onEnded([](void *screen) { static_cast<Screen *>(screen)->wake(); }, this);
  server->start();

  // The compositor's end is the server's from here on. It is closed by the server going away,
  // which is what reap() does once the client's end has closed.
  (void)pair.first.release();

  windows_.push_back(Entry{std::move(service), std::move(server)});
  if (panel) {
    panel_ = identifier;
  } else if (overlay) {
    // Outside the layout, so it takes room from nothing. Until setGeometry says otherwise it is a
    // small rectangle at the top left: a client that has not asked yet has not measured yet, and a
    // window with no place at all would have nowhere for its first frame to go.
    overlays_.push_back(Overlay{identifier, {0, 0, kOverlayStartExtent, kOverlayStartExtent}});
  } else {
    layout_.add(identifier);
  }
  arrange();

  // After the layout, because the seat cannot be told to focus a window it has not been placed yet.
  // A window nobody has clicked on still has to be typed at, and the newest is the one somebody
  // just asked for.
  std::vector<Delivery> deliveries;
  seat_.focusOn(identifier, deliveries);
  deliver(deliveries);
  redecorate();

  return pair.second.release();
}

void Screen::reap() {
  for (auto entry = windows_.begin(); entry != windows_.end();) {
    if (!entry->server->finished()) {
      ++entry;
      continue;
    }

    auto identifier = entry->service->identifier();
    if (panel_ == identifier) {
      panel_ = 0;
    }

    std::erase_if(overlays_,
                  [identifier](const Overlay &overlay) { return overlay.window == identifier; });

    // Harmless for an overlay or the panel, neither of which the layout ever held: removing one it
    // does not have is what holds() answers false for.
    layout_.remove(identifier);
    scene_.forget(identifier);
    entry = windows_.erase(entry);
  }

  arrange();
}

uint32_t Screen::closeAllWindows() {
  uint32_t asked = 0;
  for (auto &entry : windows_) {
    // The panel too. It is the desktop and it is a client like any other; a stop that left it
    // drawing would be a stop with a launcher still on the screen.
    entry.service->close();
    ++asked;
  }

  return asked;
}

void Screen::closeWindow(uint32_t identifier) {
  auto *service = windowFor(identifier);
  if (service == nullptr) {
    return;
  }

  // Asked, and that is all. The window is the client's until its channel closes; what closing means
  // -- saving, asking somebody, refusing -- is the client's too. What takes the window down is that
  // channel going, which the server says as its loop ends and reap() sweeps.
  desktop::base::logInfo("Asking window %u to close.", identifier);
  service->close();
}

const Screen::Overlay *Screen::overlayFor(uint32_t identifier) const {
  for (const auto &overlay : overlays_) {
    if (overlay.window == identifier) {
      return &overlay;
    }
  }

  return nullptr;
}

WindowService *Screen::windowFor(uint32_t identifier) {
  auto *entry = entryFor(identifier);
  return entry ? entry->service.get() : nullptr;
}

Screen::Entry *Screen::entryFor(uint32_t identifier) {
  for (auto &entry : windows_) {
    if (entry.service->identifier() == identifier) {
      return &entry;
    }
  }

  return nullptr;
}

bool Screen::chooseCursor(uint32_t identifier, std::string_view name) {
  auto *entry = entryFor(identifier);
  if (entry == nullptr || (!name.empty() && !cursors_.contains(name))) {
    return false;
  }

  entry->cursor = name;
  recursor();
  return true;
}

void Screen::recursor() {
  auto part = seat_.part();

  std::string_view name = desktop::icons::cursors::kArrow;
  if (part == Part::kContent) {
    if (const auto *entry = entryFor(seat_.under()); entry && !entry->cursor.empty()) {
      name = entry->cursor;
    }
  } else if (desktop::compositor::resizes(part)) {
    name = desktop::compositor::cursorFor(layout_.reach(seat_.under(), part));
  } else {
    name = desktop::compositor::cursorFor(part);
  }

  if (name == shown_) {
    return;
  }

  shown_ = name;
  auto found = cursors_.find(name);
  scene_.setCursor(found != cursors_.end() ? std::optional(found->second) : std::nullopt);
  wake();
}

void Screen::deliver(std::vector<Delivery> &deliveries) {
  for (const auto &delivery : deliveries) {
    if (auto *service = windowFor(delivery.window)) {
      service->post(delivery.event);
    }
  }

  deliveries.clear();
}

void Screen::pointer(uint8_t motion, int32_t x, int32_t y, uint16_t button, uint8_t action,
                     int32_t scrollVertical, int32_t scrollHorizontal) {
  std::vector<Delivery> deliveries;
  auto gesture =
      seat_.pointer(motion, x, y, button, action, scrollVertical, scrollHorizontal, deliveries);
  deliver(deliveries);

  // What the frames look like first, because a press that also closes a window should be seen to
  // have gone down on it.
  if (seat_.pointing() != drawn_) {
    drawn_ = seat_.pointing();
    redecorate();
  }

  // A drag says where an edge of a frame has reached, in the output's pixels. The layout works in
  // logical units and is the one that knows whether that edge is a divider it may move.
  if (gesture.dragged) {
    layout_.divide(gesture.window, gesture.grip, logicalPoint(gesture.x, scale_),
                   logicalPoint(gesture.y, scale_) - (panel_ ? 36 : 0));
    arrange();
  }

  if (gesture.closed) {
    closeWindow(gesture.window);
  }

  recursor();
  if (seat_.placed()) {
    scene_.placeCursor(seat_.x(), seat_.y());
    wake();
  }
}

void Screen::key(uint16_t code, uint8_t action) {
  std::vector<Delivery> deliveries;
  seat_.key(code, action, deliveries);
  deliver(deliveries);
}

void Screen::arrange() {
  std::vector<Placement> placements;
  auto width = desktop::compositor::logicalFor(scene_.output().width, scale_);
  auto height = desktop::compositor::logicalFor(scene_.output().height, scale_);
  auto reserved = panel_ ? std::min(36u, height) : 0u;
  layout_.resize(width, height - reserved);

  // An overlay whose screen shrank under it. Held again rather than left where it was, so that a
  // menu does not end up half off the edge of a display somebody resized.
  for (auto &overlay : overlays_) {
    overlay.area = hold(static_cast<int32_t>(overlay.area.x), static_cast<int32_t>(overlay.area.y),
                        overlay.area.width, overlay.area.height);
  }

  for (auto &entry : windows_) {
    auto identifier = entry.service->identifier();
    auto area = layout_.areaOf(identifier);
    area.y += reserved;
    if (identifier == panel_) {
      area = {0, 0, width, reserved};
    } else if (const auto *overlay = overlayFor(identifier)) {
      area = overlay->area;
    }

    // Logical on the way in and the output's pixels from here on. The frame is inset in pixels
    // rather than in logical units because pixelsFor(x) + pixelsFor(width) is not
    // pixelsFor(x + width): a content rectangle worked out in logical units would be one whose
    // edges miss the border drawn around it.
    Rectangle frame{desktop::compositor::pixelsFor(area.x, scale_),
                    desktop::compositor::pixelsFor(area.y, scale_),
                    desktop::compositor::pixelsFor(area.width, scale_),
                    desktop::compositor::pixelsFor(area.height, scale_)};
    // The same rectangle twice is a window with no chrome around it, which the panel and an overlay
    // both are: a menu draws its own edge and a frame around one would be a second border.
    auto content =
        (identifier == panel_) || overlayFor(identifier) ? frame : scene_.frame().content(frame);

    scene_.place(identifier, frame, content);

    // And logical again on the way to the client, rounded down by logicalFor, so that a window is
    // never told it is larger than the memory it is about to be given.
    entry.service->reconfigure(desktop::compositor::logicalFor(content.width, scale_),
                               desktop::compositor::logicalFor(content.height, scale_), scale_);
    placements.push_back({identifier, frame, content, scale_});
  }

  // Last in both orders, which is the whole of what makes one an overlay. Drawing follows the
  // scene's order and pointing follows the seat's, and both take the last of them -- so without
  // this a window made after an overlay would be over it, since place() puts a new window last.
  for (const auto &overlay : overlays_) {
    scene_.raise(overlay.window);

    auto found =
        std::find_if(placements.begin(), placements.end(), [&overlay](const Placement &placement) {
          return placement.window == overlay.window;
        });
    if (found != placements.end()) {
      std::rotate(found, found + 1, placements.end());
    }
  }

  // The seat is told last, because which window is being pointed at is a question about where the
  // windows ended up.
  std::vector<Delivery> deliveries;
  seat_.place(std::move(placements), deliveries);
  deliver(deliveries);

  // And the frames and the cursor after that, because which one is active, which button the pointer
  // has ended up on and which edge it is on are all what the seat has just decided.
  drawn_ = seat_.pointing();
  redecorate();
  recursor();
}

void Screen::redecorate() {
  for (auto &entry : windows_) {
    auto identifier = entry.service->identifier();

    Chrome chrome;
    chrome.title = entry.service->title();
    chrome.active = identifier == seat_.focus();
    chrome.hovered = identifier == drawn_.window ? drawn_.hovered : Part::kNone;
    chrome.pressed = identifier == drawn_.window ? drawn_.pressed : Part::kNone;

    scene_.decorate(identifier, chrome);
  }
}

// The mode and the framebuffer, asked for once at startup. A free function because it is the only
// thing here that runs before there is a Screen to run it on.
desktop::base::Task readMode(desktop::base::Executor &executor,
                             desktop::rpc::Display::Client &display, uint32_t &width,
                             uint32_t &height, uint32_t &stride, uint32_t &generation,
                             desktop::PagesetHandle &pages, uint64_t &size) {
  auto mode = co_await display.modeRequest().send();
  if (mode.ok()) {
    width = mode.results().getWidth();
    height = mode.results().getHeight();
    stride = mode.results().getStride();
    generation = mode.results().getGeneration();

    auto frame = co_await display.frameRequest().send();
    if (frame.ok()) {
      pages = frame.handles.pages;
      size = frame.results().getSize();
    }
  }

  executor.stop();
}

bool Screen::attach(desktop::ChannelHandle device) {
  // Before the display, because a font that cannot be read is a caption without words and not a
  // reason to fail: Font::open has already said which file it could not open. Once, here, rather
  // than per mode -- what a resize remakes is the face, not the mapping.
  font_ = desktop::font::Font::open(kTitleFont);

  // The same for the pictures: a set that cannot be read leaves frames without glyphs and the
  // screen without a pointer, and Icons::open has said why.
  windowIcons_ = desktop::drawing::Icons::open(desktop::icons::window::kSet);
  if (auto cursors = desktop::drawing::Icons::open(desktop::icons::cursors::kSet)) {
    for (size_t index = 0; index < cursors->count(); ++index) {
      auto name = cursors->name(index);
      if (auto icon = cursors->find(name)) {
        cursors_.emplace(name, std::move(*icon));
      }
    }
  }

  desktop::base::rpc::Client transport(executor_, device, desktop::rpc::Display::kInterfaceId);
  desktop::rpc::Display::Client display(transport);
  transport.start();

  desktop::PagesetHandle pages;
  uint64_t size = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;

  executor_.spawn(readMode(executor_, display, width, height, stride, generation_, pages, size));
  executor_.run();
  transport.stop();

  if (!pages.isValid()) {
    desktop::base::logError("The display answered no framebuffer.");
    return false;
  }

  // The whole of what the display handed out, which is its largest mode rather than its current
  // one. Mapped once and never again: a resize moves the mode within this memory, so there is no
  // moment where the screen is somewhere else.
  extent_ = static_cast<size_t>(size);

  try {
    frame_ = desktop::base::Pageset(desktop::base::PagesetRef(pages, extent_));
    mapping_ = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent_);
    pixels_ = reinterpret_cast<uint32_t *>(
        mapping_.map(frame_, extent_, desktop::MemoryPermissions::kReadWrite,
                     desktop::MemoryCache::kWriteBack, 0, mapping_.start()));
  } catch (const std::exception &thrown) {
    desktop::base::logError("Could not map the framebuffer: %s.", thrown.what());
    return false;
  }

  return resize(width, height, stride);
}

bool Screen::resize(uint32_t width, uint32_t height, uint32_t stride) {
  if (width == 0 || height == 0 || static_cast<size_t>(stride) * height > extent_) {
    desktop::base::logError("A %ux%u mode of stride %u does not fit the framebuffer.", width,
                            height, stride);
    return false;
  }

  // Remade with the mode, because a scale is a property of the screen and the size of a caption
  // follows from it. Cheap: the file is already mapped and what this costs is a face and an empty
  // cache.
  title_ = openTitleFace(font_.get(), scale_);

  scene_.attach({pixels_, width, height, stride, scale_}, title_.get(), windowIcons_.get());
  seat_.attach(width, height, scale_);
  layout_.resize(desktop::compositor::logicalFor(width, scale_),
                 desktop::compositor::logicalFor(height, scale_));
  arrange();

  return true;
}

bool Screen::rescale(uint32_t scale) {
  if ((scale == scale_) || !valid()) {
    return true;
  }

  scale_ = scale;
  const auto &output = scene_.output();
  return resize(output.width, output.height, output.stride);
}

void Screen::wake() {
  // Set here rather than inside the pass, because a Task is queued and does not run before this
  // returns: two calls before it started would otherwise be two passes.
  if (presenting_ || display_ == nullptr) {
    return;
  }

  presenting_ = true;
  executor_.spawn(present());
}

desktop::base::Task Screen::present() {
  // Round again for whatever was committed while a rectangle was in flight, until a pass finds
  // nothing marked.
  for (auto again = true; again;) {
    again = false;

    // Composited first and taken together, before anything is awaited: these are the commits whose
    // damage is in the rectangles about to go up, and one arriving during a round trip belongs to
    // the next pass instead.
    auto rectangles = scene_.composite();
    std::vector<uint32_t> carried;

    for (auto &entry : windows_) {
      entry.service->carry();
      carried.push_back(entry.service->identifier());
    }

    for (const auto &rectangle : rectangles) {
      auto request = display_->flushRequest();
      request.setX(rectangle.x);
      request.setY(rectangle.y);
      request.setWidth(rectangle.width);
      request.setHeight(rectangle.height);

      auto shown = co_await request.send();
      if (!shown.ok()) {
        // Marked again rather than forgotten, so a later pass puts up what this one could not. What
        // was composited is in the framebuffer either way.
        desktop::base::logWarning("Putting %ux%u at %u,%u on the screen failed with %ld.",
                                  rectangle.width, rectangle.height, rectangle.x, rectangle.y,
                                  static_cast<long>(shown.status()));
        scene_.damage(rectangle);
      }
    }

    // By identifier, because a client can close its channel while a rectangle of its frame is in
    // flight and reap() is then free to take the window away.
    for (auto identifier : carried) {
      if (auto *service = windowFor(identifier)) {
        service->presented();
      }
    }

    again = !rectangles.empty();
  }

  reap();
  presenting_ = false;

  // Reaping uncovers what a window that has gone was hiding.
  if (scene_.dirty()) {
    wake();
  }
}

// The one interface a client opens. All it does is hand out windows: what a window is, is a channel
// of its own, so there is nothing else for this to be asked.
class CompositorService : public desktop::rpc::Compositor::Service {
public:
  explicit CompositorService(Screen &screen) : screen_(screen) {}

  desktop::base::rpc::Handled createWindow(CreateWindowContext context) override {
    screen_.reap();

    auto window =
        screen_.createWindow(context.params().getTitle().cStr(), context.params().getRole());
    if (!window.isValid()) {
      context.fail(desktop::SystemCallError::kNoMemory);
      co_return;
    }

    context.handles.window = window;
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled closeAll(CloseAllContext context) override {
    screen_.reap();

    auto asked = screen_.closeAllWindows();
    desktop::base::logInfo("Asked %u window(s) to close.", asked);
    context.results().setWindows(asked);
    context.reply();
    co_return;
  }

private:
  Screen &screen_;
};

class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, CompositorService &service)
      : executor_(executor), service_(service) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    reap();

    auto server = std::make_unique<desktop::rpc::Compositor::Server>(
        executor_, context.paramHandles.client, service_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

  void reap() {
    for (auto caller = callers_.begin(); caller != callers_.end();) {
      if ((*caller)->finished()) {
        caller = callers_.erase(caller);
      } else {
        ++caller;
      }
    }
  }

private:
  desktop::base::Executor &executor_;
  CompositorService &service_;
  std::vector<std::unique_ptr<desktop::rpc::Compositor::Server>> callers_;
};

desktop::base::Task openDevices(desktop::base::Executor &executor, desktop::ChannelHandle bootstrap,
                                desktop::ChannelHandle &found) {
  desktop::base::rpc::Client transport(executor, bootstrap,
                                       desktop::rpc::ServiceRegistry::kInterfaceId);
  desktop::rpc::ServiceRegistry::Client registry(transport);
  transport.start();

  auto request = registry.openRequest();
  request.setName("devices");

  auto opened = co_await request.send();
  if (opened.ok()) {
    found = opened.handles.service;
  }

  transport.stop();
  executor.stop();
}

desktop::base::Task attachDevice(desktop::base::Executor &executor,
                                 desktop::rpc::DeviceRegistry::Client &devices, const char *name,
                                 desktop::ChannelHandle &found) {
  auto request = devices.openRequest();
  request.setName(name);
  auto opened = co_await request.send();
  if (opened.ok()) {
    found = opened.handles.device;
  }
  executor.stop();
}

desktop::base::Task probeGpu(desktop::base::Executor &executor) {
  auto *gpu = desktop_gpu_open();
  desktop_gpu_capabilities capabilities{};
  auto *context = static_cast<desktop_gpu_context *>(nullptr);
  auto *resource = static_cast<desktop_gpu_resource *>(nullptr);
  auto mappingSucceeded = false;

  if (gpu && !desktop_gpu_get_capabilities(gpu, &capabilities)) {
    context = desktop_gpu_context_create(gpu, "compositor-probe", 1);
  }
  if (context) {
    resource = desktop_gpu_resource_create(context, kGpuMemoryHost3d, kGpuBlobMappable, 0,
                                           capabilities.blob_alignment);
  }
  if (resource) {
    size_t size = 0;
    if (auto *mapping = desktop_gpu_resource_map(resource, nullptr, &size)) {
      __builtin_memset(mapping, 0, size);
      mappingSucceeded = !desktop_gpu_resource_unmap(resource);
    }
  }

  if (mappingSucceeded) {
    desktop::base::logInfo(
        "GPU transport: %s, Venus capset %u, %llu MB aperture; CPU drawing remains active.",
        capabilities.device, capabilities.capset_version,
        static_cast<unsigned long long>(capabilities.aperture_size / (1024 * 1024)));
  } else if (gpu) {
    desktop::base::logWarning("The GPU blob mapping probe failed; using CPU drawing.");
  }

  desktop_gpu_resource_destroy(resource);
  desktop_gpu_context_destroy(context);
  desktop_gpu_close(gpu);
  executor.stop();
  co_return;
}

// Follows the pointer for as long as this runs, and moves the cursor.
desktop::base::Task readPointer(desktop::rpc::Pointer::Client &pointer, Screen &screen) {
  auto axes = co_await pointer.axesRequest().send();
  if (!axes.ok()) {
    desktop::base::logError("Asking pointer/0 what it reports in failed with %ld.",
                            static_cast<long>(axes.status()));
    co_return;
  }

  screen.axes(axes.results().getAbsolute(), axes.results().getWidth(), axes.results().getHeight());
  desktop::base::logInfo("pointer/0 is %s in %ux%u.",
                         axes.results().getAbsolute() ? "absolute" : "relative",
                         axes.results().getWidth(), axes.results().getHeight());

  for (;;) {
    auto request = pointer.readRequest();
    request.setCount(64);

    auto received = co_await request.send();
    if (!received.ok()) {
      desktop::base::logError("Reading pointer/0 failed with %ld.",
                              static_cast<long>(received.status()));
      co_return;
    }

    for (auto event : received.results().getEvents()) {
      screen.pointer(static_cast<uint8_t>(event.getMotion()), event.getX(), event.getY(),
                     static_cast<uint16_t>(event.getButton()),
                     static_cast<uint8_t>(event.getAction()), event.getScrollVertical(),
                     event.getScrollHorizontal());
    }
  }
}

// And the keyboard, which reaches whichever window is being typed at rather than the console
// directly. There is one keyboard and the compositor is what decides who is listening to it.
desktop::base::Task readKeyboard(desktop::rpc::Keyboard::Client &keyboard, Screen &screen) {
  for (;;) {
    auto request = keyboard.readRequest();
    request.setCount(64);

    auto received = co_await request.send();
    if (!received.ok()) {
      desktop::base::logError("Reading keyboard/0 failed with %ld.",
                              static_cast<long>(received.status()));
      co_return;
    }

    for (auto event : received.results().getEvents()) {
      screen.key(static_cast<uint16_t>(event.getKey()), static_cast<uint8_t>(event.getAction()));
    }
  }
}

// Follows the display's mode for as long as this runs. A long-pending call and not a poll, exactly
// as the console's was: the generation the screen is laid out for goes out with the request, and
// the answer comes back when the device is on a different one.
desktop::base::Task watchDisplay(desktop::rpc::Display::Client &display, Screen &screen,
                                 uint32_t generation) {
  for (;;) {
    auto request = display.watchRequest();
    request.setSince(generation);

    auto changed = co_await request.send();
    if (!changed.ok()) {
      desktop::base::logError("Watching the display failed with %ld.",
                              static_cast<long>(changed.status()));
      co_return;
    }

    auto width = changed.results().getWidth();
    auto height = changed.results().getHeight();
    generation = changed.results().getGeneration();

    if (!screen.resize(width, height, changed.results().getStride())) {
      co_return;
    }

    desktop::base::logInfo("The screen is %ux%u at a scale of %u/120.", width, height,
                           screen.scale());
    screen.wake();
  }
}
} // namespace

int main(int, char *argv[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  auto bootstrap = desktop::base::bootstrapChannel();
  if (!bootstrap.isValid()) {
    desktop::base::logWarning("Created holding no channel, so there is no display to reach.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  desktop::ChannelHandle devices;
  executor.spawn(openDevices(executor, bootstrap, devices));
  executor.run();

  if (!devices.isValid()) {
    desktop::base::logError("Could not reach the device registry.");
    return 1;
  }

  desktop::ChannelHandle device;
  desktop::ChannelHandle pointerDevice;
  desktop::ChannelHandle keyboardDevice;

  {
    desktop::base::rpc::Client transport(executor, devices,
                                         desktop::rpc::DeviceRegistry::kInterfaceId);
    desktop::rpc::DeviceRegistry::Client registry(transport);
    transport.start();
    executor.spawn(attachDevice(executor, registry, "display/0", device));
    executor.run();
    executor.spawn(attachDevice(executor, registry, "pointer/0", pointerDevice));
    executor.run();
    executor.spawn(attachDevice(executor, registry, "keyboard/0", keyboardDevice));
    executor.run();
    transport.stop();
  }

  if (!device.isValid()) {
    desktop::base::logError("There is no display to compose onto.");
    return 1;
  }

  DisplaySettings displaySettings;
  Screen screen(executor, displaySettings.scale());
  if (!screen.attach(device)) {
    return 1;
  }

  // Held for as long as this program runs: every frame flushes through it, so the transport is the
  // compositor's own rather than something a caller brings.
  desktop::base::rpc::Client displayTransport(executor, device,
                                              desktop::rpc::Display::kInterfaceId);
  desktop::rpc::Display::Client display(displayTransport);
  displayTransport.start();
  screen.serve(display);

  executor.spawn(probeGpu(executor));
  executor.run();

  desktop::base::logInfo("%s is composing a %u by %u logical screen at a scale of %u/120.", argv[0],
                         screen.layout().width(), screen.layout().height(), screen.scale());

  CompositorService compositor(screen);
  ProviderImplementation answering(executor, compositor);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();

  executor.spawn(watchDisplay(display, screen, screen.generation()));

  // A scale saved while this runs is applied as it is saved.
  displaySettings.follow(executor, [&screen](uint32_t scale) {
    if (screen.rescale(scale)) {
      desktop::base::logInfo("The screen is at a scale of %u/120.", scale);
      screen.wake();
    }
  });

  // Both optional by design, and for the reason the console's keyboard already was: a screen with
  // nothing to type at is still a screen. There is no hotplug path yet, so no retry loop belongs
  // here.
  std::unique_ptr<desktop::base::rpc::Client> pointerTransport;
  std::unique_ptr<desktop::rpc::Pointer::Client> pointerClient;
  if (pointerDevice.isValid()) {
    pointerTransport = std::make_unique<desktop::base::rpc::Client>(
        executor, pointerDevice, desktop::rpc::Pointer::kInterfaceId);
    pointerClient = std::make_unique<desktop::rpc::Pointer::Client>(*pointerTransport);
    pointerTransport->start();
    executor.spawn(readPointer(*pointerClient, screen));
  } else {
    desktop::base::logWarning("No pointer/0 is available, so there is no cursor.");
  }

  std::unique_ptr<desktop::base::rpc::Client> keyboardTransport;
  std::unique_ptr<desktop::rpc::Keyboard::Client> keyboardClient;
  if (keyboardDevice.isValid()) {
    keyboardTransport = std::make_unique<desktop::base::rpc::Client>(
        executor, keyboardDevice, desktop::rpc::Keyboard::kInterfaceId);
    keyboardClient = std::make_unique<desktop::rpc::Keyboard::Client>(*keyboardTransport);
    keyboardTransport->start();
    executor.spawn(readKeyboard(*keyboardClient, screen));
  } else {
    desktop::base::logWarning("No keyboard/0 is available; window input will remain pending.");
  }

  executor.run();

  desktop::base::logError("The loop ended, which it should not have.");
  return 1;
}
