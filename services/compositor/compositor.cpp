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
#include <cstdint>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <display.capnp.h>
#include <display.rpc.h>
#include <exception>
#include <font/font.h>
#include <keyboard.capnp.h>
#include <keyboard.rpc.h>
#include <memory>
#include <pointer.capnp.h>
#include <pointer.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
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

#ifndef DESKTOP_DISPLAY_SCALE
#define DESKTOP_DISPLAY_SCALE 240
#endif

// How dense the screen is taken to be, in 120ths. There is nothing to ask: virtio-gpu negotiates no
// EDID, so the device knows how many pixels it has and nothing about how large they are. It comes
// from the build for now, beside the size the same build asks QEMU for.
constexpr uint32_t kOutputScale = DESKTOP_DISPLAY_SCALE;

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

// What a window may ask for. A buffer is memory this allocates on a client's word, so both of these
// are here to stop one client taking the machine rather than because anything needs the room.
constexpr uint32_t kMaximumExtent = 8192;
constexpr size_t kMaximumBuffers = 4;

using desktop::compositor::Chrome;
using desktop::compositor::Delivery;
using desktop::compositor::Layout;
using desktop::compositor::Part;
using desktop::compositor::Placement;
using desktop::compositor::Rectangle;
using desktop::compositor::Scene;
using desktop::compositor::Seat;

// How many events a window that is not reading may fall behind by before the oldest are dropped.
//
// Dropped rather than the compositor waiting, which is the trade a log line makes and a frame does
// not: a client that has stopped reading its input is a client that has stopped, and holding the
// pointer still for it would stop everything else too.
constexpr size_t kQueuedInput = 256;

::InputKind kindOf(desktop::compositor::Input kind) {
  switch (kind) {
  case desktop::compositor::Input::kKey:
    return ::InputKind::KEY;
  case desktop::compositor::Input::kMotion:
    return ::InputKind::MOTION;
  case desktop::compositor::Input::kButton:
    return ::InputKind::BUTTON;
  case desktop::compositor::Input::kScroll:
    return ::InputKind::SCROLL;
  case desktop::compositor::Input::kEnter:
    return ::InputKind::ENTER;
  case desktop::compositor::Input::kLeave:
    return ::InputKind::LEAVE;
  case desktop::compositor::Input::kFocused:
    return ::InputKind::FOCUSED;
  case desktop::compositor::Input::kUnfocused:
    return ::InputKind::UNFOCUSED;
  case desktop::compositor::Input::kClose:
    return ::InputKind::CLOSE;
  }

  return ::InputKind::MOTION;
}

// Memory a window draws into, and this reads out of.
struct Buffer {
  uint32_t identifier = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
  size_t extent = 0;

  desktop::base::Pageset pages;
  desktop::base::Vmar mapping;
  const uint32_t *pixels = nullptr;
};

class WindowService;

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
  explicit Screen(desktop::base::Executor &executor);
  ~Screen();

  bool attach(desktop::ChannelHandle device);
  void serve(desktop::rpc::Display::Client &display) { display_ = &display; }

  bool valid() const { return pixels_ != nullptr; }
  uint32_t scale() const { return scale_; }
  uint32_t generation() const { return generation_; }

  // A window and its channel, or an invalid handle when one could not be made. The title is what
  // the frame around it says; nothing else reads it.
  desktop::ChannelHandle createWindow(std::string title);

  // Drops the windows whose channels have closed. Swept rather than notified, exactly as the
  // console sweeps its callers -- but a window's server says when its loop has ended, because a
  // client that has gone commits no more frames and so nothing else would ask.
  void reap();

  // Asks a window to close, which is what pressing close on its frame does. What takes it down is
  // the client closing its channel, which reap() sweeps.
  void closeWindow(uint32_t identifier);

  Scene &scene() { return scene_; }
  Layout &layout() { return layout_; }

  // Says the frame around each window has changed, whether or not the layout did.
  void redecorate();

  // Says the display is a different size now. The windows are laid out again and told.
  bool resize(uint32_t width, uint32_t height, uint32_t stride);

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

  struct Entry {
    std::unique_ptr<WindowService> service;
    std::unique_ptr<desktop::rpc::Window::Server> server;
  };

  desktop::base::Executor &executor_;
  desktop::rpc::Display::Client *display_ = nullptr;

  // The whole of what the display handed out, which is its largest mode rather than its current
  // one. Mapped once and never again: a resize moves the mode within this memory.
  desktop::base::Pageset frame_;
  desktop::base::Vmar mapping_;
  uint32_t *pixels_ = nullptr;
  size_t extent_ = 0;
  uint32_t generation_ = 0;
  uint32_t scale_ = kOutputScale;

  // The font a caption is drawn in, opened once. The mapping outlives every face made from it, so
  // the two are held together and in this order: a Face reads through the bytes and does not own
  // them.
  std::unique_ptr<desktop::font::Font> font_;
  std::unique_ptr<desktop::font::Face> title_;

  Scene scene_;
  Layout layout_;
  Seat seat_;
  std::vector<Entry> windows_;
  uint32_t nextWindow_ = 1;
  bool presenting_ = false;

  // Which caption button is being held down, and on which window. Held here rather than in the
  // Seat's answer alone, because what the screen is drawing has to survive the report that said so.
  uint32_t pressedWindow_ = 0;
  Part pressed_ = Part::kNone;
};

// One window: a client's rectangle of the screen and the memory behind it.
//
// A channel of its own per window rather than one carrying all of a client's, because closing it is
// how a window is destroyed and a client may hold more than one. The channel is the identity here
// the way it is everywhere else.
class WindowService : public desktop::rpc::Window::Service {
public:
  WindowService(Screen &screen, uint32_t identifier, std::string title)
      : screen_(screen), identifier_(identifier), title_(std::move(title)) {}

  uint32_t identifier() const { return identifier_; }
  const std::string &title() const { return title_; }

  // What this window was last told to be. The generation moves only when one of the other three
  // does, so a client that passes back what it drew for is asking about a real change.
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  uint32_t scale() const { return scale_; }
  uint32_t generation() const { return generation_; }

  // Says it is a different size or density now. Nothing happens when it is neither.
  void reconfigure(uint32_t width, uint32_t height, uint32_t scale) {
    if (width == width_ && height == height_ && scale == scale_) {
      return;
    }

    width_ = width;
    height_ = height;
    scale_ = scale;
    ++generation_;

    auto waiting = std::move(configuring_);
    configuring_.clear();

    for (auto &context : waiting) {
      answer(context);
    }
  }

  // Marks the commits whose damage the pass about to run has taken. One arriving after this is the
  // next pass's, and answering it with this one would be telling a client its frame is on the
  // screen before it has been drawn.
  void carry() {
    for (auto &pending : committing_) {
      pending.carried = true;
    }
  }

  // Asks the client to close, once. A request and not an order: the window is the client's until
  // its channel closes, and nothing here forces one that does not answer. A client that ignores it
  // keeps its window, which is the honest cost of the client owning what it draws in.
  void close() {
    if (closing_) {
      return;
    }

    closing_ = true;

    desktop::compositor::Event event;
    event.kind = desktop::compositor::Input::kClose;
    post(event);
  }

  // Queues one event, and answers a read that was waiting for one.
  void post(const desktop::compositor::Event &event) {
    if (input_.size() == kQueuedInput) {
      input_.pop_front();
    }

    input_.push_back(event);

    if (reading_.empty()) {
      return;
    }

    auto waiting = std::move(reading_);
    reading_.clear();

    for (auto &context : waiting) {
      answer(context);
    }
  }

  // Answers those, now that what they drew is on the screen.
  void presented() {
    for (auto pending = committing_.begin(); pending != committing_.end();) {
      if (!pending->carried) {
        ++pending;
        continue;
      }

      auto released =
          pending->context.results().initReleased(static_cast<unsigned>(pending->released.size()));
      for (unsigned index = 0; index < released.size(); ++index) {
        released.set(index, pending->released[index]);
      }

      pending->context.reply();
      pending = committing_.erase(pending);
    }
  }

  desktop::base::rpc::Handled input(InputContext context) override {
    if (!context.params().getCount()) {
      context.results().initEvents(0);
      context.reply();
      co_return;
    }

    if (input_.empty()) {
      // Kept, which is what keeping the call pending is -- exactly as a console keeps a read.
      reading_.push_back(std::move(context));
      co_return;
    }

    answer(context);
    co_return;
  }

  desktop::base::rpc::Handled configure(ConfigureContext context) override {
    // A client that is behind is told at once, and one that is not waits. The generation rather
    // than a subscription, for the reason Display.watch gives: there is nowhere to keep what a
    // particular client has been told that is not the client.
    if (context.params().getSince() != generation_) {
      answer(context);
      co_return;
    }

    configuring_.push_back(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled acquire(AcquireContext context) override {
    auto width = context.params().getWidth();
    auto height = context.params().getHeight();

    if (width == 0 || height == 0 || width > kMaximumExtent || height > kMaximumExtent) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    if (buffers_.size() >= kMaximumBuffers) {
      context.fail(desktop::SystemCallError::kNoMemory);
      co_return;
    }

    auto stride = width * static_cast<uint32_t>(sizeof(uint32_t));
    auto extent = static_cast<size_t>(stride) * height;

    Buffer buffer;
    buffer.identifier = nextBuffer_++;
    buffer.width = width;
    buffer.height = height;
    buffer.stride = stride;
    buffer.extent = extent;

    desktop::PagesetHandle copy;

    try {
      buffer.pages = desktop::base::PagesetRef::create(extent);
      buffer.pages.alloc(0, extent);
      buffer.mapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
      buffer.pixels = reinterpret_cast<const uint32_t *>(
          buffer.mapping.map(buffer.pages, extent, desktop::MemoryPermissions::kReadWrite,
                             desktop::MemoryCache::kWriteBack, 0, buffer.mapping.start()));

      // The client's own handle to the same pages. It may write them, and it may not shrink them:
      // a pageset only ever grows, so the size answered here is the size this keeps reading.
      copy = buffer.pages
                 .duplicate(desktop::PagesetRights::kTransfer | desktop::PagesetRights::kRead |
                            desktop::PagesetRights::kWrite | desktop::PagesetRights::kObserve)
                 .release();
    } catch (const std::exception &thrown) {
      desktop::base::logWarning("Could not give window %u a %ux%u buffer: %s.", identifier_, width,
                                height, thrown.what());
      context.fail(desktop::SystemCallError::kNoMemory);
      co_return;
    }

    context.results().setBuffer(buffer.identifier);
    context.results().setSize(extent);
    context.results().setStride(stride);
    context.handles.pages = copy;
    buffers_.push_back(std::move(buffer));

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled release(ReleaseContext context) override {
    auto wanted = context.params().getBuffer();

    for (auto entry = buffers_.begin(); entry != buffers_.end(); ++entry) {
      if (entry->identifier != wanted) {
        continue;
      }

      // Refused while it is the frame on the screen, because what would replace it is nothing.
      if (wanted == showing_) {
        context.fail(desktop::SystemCallError::kNotReady);
        co_return;
      }

      buffers_.erase(entry);
      context.reply();
      co_return;
    }

    context.fail(desktop::SystemCallError::kNotFound);
    co_return;
  }

  desktop::base::rpc::Handled commit(CommitContext context) override {
    auto wanted = context.params().getBuffer();
    const auto *buffer = find(wanted);

    if (buffer == nullptr) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    Pending pending{std::move(context), {}, false};

    // The buffer this replaces is the one the client may draw into next. Not the one just
    // committed: that is what the screen is made of now, and it is what this reads again when
    // something above the window goes away.
    //
    // Committing the buffer already on the screen releases nothing and is not an error. It is a
    // client that keeps one buffer and draws into it -- which is what a terminal is, and what the
    // framebuffer let the console be. What it gives up is that this may be copying the buffer
    // while the client is writing it; what it saves is copying the last frame forward every time
    // one character changed.
    if (showing_ != 0 && showing_ != wanted && find(showing_) != nullptr) {
      pending.released.push_back(showing_);
    }

    auto first = showing_ == 0;
    showing_ = wanted;

    screen_.scene().show(identifier_, {buffer->pixels, buffer->width, buffer->height,
                                       buffer->stride, pending.context.params().getScale()});

    // A window showing its first frame has all of itself to show. After that a commit says which
    // of its pixels changed, and a client that changed none has committed a frame that looks like
    // the last one -- which is a thing to answer, not a thing to draw.
    if (first) {
      screen_.scene().damageWindow(identifier_, {0, 0, buffer->width, buffer->height});
    } else {
      for (auto damage : pending.context.params().getDamage()) {
        screen_.scene().damageWindow(
            identifier_, {damage.getX(), damage.getY(), damage.getWidth(), damage.getHeight()});
      }
    }

    committing_.push_back(std::move(pending));

    // Not awaited. A handler that suspended here would be a frame holding a context whose server
    // the client can close from under it, and there is nothing for the caller to learn from this
    // coroutine that the reply does not already carry.
    screen_.wake();
    co_return;
  }

private:
  struct Pending {
    CommitContext context;
    std::vector<uint32_t> released;
    bool carried = false;
  };

  const Buffer *find(uint32_t identifier) const {
    for (const auto &buffer : buffers_) {
      if (buffer.identifier == identifier) {
        return &buffer;
      }
    }

    return nullptr;
  }

  void answer(InputContext &context) {
    auto wanted = context.params().getCount();
    auto count = wanted < input_.size() ? wanted : static_cast<uint32_t>(input_.size());
    auto events = context.results().initEvents(count);

    for (uint32_t index = 0; index < count; ++index) {
      const auto &event = input_.front();
      auto built = events[index];

      built.setKind(kindOf(event.kind));
      built.setX(event.x);
      built.setY(event.y);
      built.setScrollVertical(event.scrollVertical);
      built.setScrollHorizontal(event.scrollHorizontal);

      // The one place the seat's numbers become the device classes' enums again. Which of the two
      // `code` holds is what the kind says.
      if (event.kind == desktop::compositor::Input::kKey) {
        built.setKey(static_cast<::Key>(event.code));
        built.setKeyAction(static_cast<::KeyAction>(event.action));
      } else if (event.kind == desktop::compositor::Input::kButton) {
        built.setButton(static_cast<::Button>(event.code));
        built.setButtonAction(static_cast<::ButtonAction>(event.action));
      }

      input_.pop_front();
    }

    context.reply();
  }

  void answer(ConfigureContext &context) {
    context.results().setWidth(width_);
    context.results().setHeight(height_);
    context.results().setScale(scale_);
    context.results().setGeneration(generation_);
    context.reply();
  }

  Screen &screen_;
  uint32_t identifier_;
  std::string title_;

  uint32_t width_ = 0;
  uint32_t height_ = 0;
  uint32_t scale_ = kOutputScale;
  uint32_t generation_ = 0;

  std::vector<Buffer> buffers_;
  uint32_t nextBuffer_ = 1;
  uint32_t showing_ = 0;

  std::vector<ConfigureContext> configuring_;
  std::vector<Pending> committing_;

  std::deque<desktop::compositor::Event> input_;
  std::vector<InputContext> reading_;
  bool closing_ = false;
};

Screen::Screen(desktop::base::Executor &executor) : executor_(executor) {}

Screen::~Screen() = default;

desktop::ChannelHandle Screen::createWindow(std::string title) {
  desktop::base::ChannelPair pair;

  try {
    pair = desktop::base::ChannelRef::create();
  } catch (const std::exception &thrown) {
    desktop::base::logWarning("Could not make a channel for a window: %s.", thrown.what());
    return {};
  }

  auto identifier = nextWindow_++;
  auto service = std::make_unique<WindowService>(*this, identifier, std::move(title));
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
  layout_.add(identifier);
  arrange();

  return pair.second.release();
}

void Screen::reap() {
  for (auto entry = windows_.begin(); entry != windows_.end();) {
    if (!entry->server->finished()) {
      ++entry;
      continue;
    }

    auto identifier = entry->service->identifier();
    layout_.remove(identifier);
    scene_.forget(identifier);
    entry = windows_.erase(entry);
  }

  arrange();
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

WindowService *Screen::windowFor(uint32_t identifier) {
  for (auto &entry : windows_) {
    if (entry.service->identifier() == identifier) {
      return entry.service.get();
    }
  }

  return nullptr;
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

  // What the frame looks like first, because a press that also closes a window should be seen to
  // have gone down on it.
  if (gesture.window != pressedWindow_ || gesture.pressed != pressed_) {
    pressedWindow_ = gesture.window;
    pressed_ = gesture.pressed;
    redecorate();
  }

  // A drag says where the window should be in the output's pixels; the layout works in logical
  // units and is the one that decides whether it may be there.
  if (gesture.moved) {
    layout_.place(gesture.window, {desktop::compositor::logicalFor(gesture.frame.x, scale_),
                                   desktop::compositor::logicalFor(gesture.frame.y, scale_),
                                   desktop::compositor::logicalFor(gesture.frame.width, scale_),
                                   desktop::compositor::logicalFor(gesture.frame.height, scale_)});
    arrange();
  }

  if (gesture.maximized) {
    layout_.maximize(gesture.window, !layout_.maximized(gesture.window));
    arrange();
  }

  if (gesture.closed) {
    closeWindow(gesture.window);
  }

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

  for (auto &entry : windows_) {
    auto identifier = entry.service->identifier();
    auto area = layout_.areaOf(identifier);

    // Logical on the way in and the output's pixels from here on. The frame is inset in pixels
    // rather than in logical units because pixelsFor(x) + pixelsFor(width) is not
    // pixelsFor(x + width): a content rectangle worked out in logical units would be one whose
    // edges miss the border drawn around it.
    Rectangle frame{desktop::compositor::pixelsFor(area.x, scale_),
                    desktop::compositor::pixelsFor(area.y, scale_),
                    desktop::compositor::pixelsFor(area.width, scale_),
                    desktop::compositor::pixelsFor(area.height, scale_)};
    auto content = scene_.frame().content(frame);

    scene_.place(identifier, frame, content);

    // And logical again on the way to the client, rounded down by logicalFor, so that a window is
    // never told it is larger than the memory it is about to be given.
    entry.service->reconfigure(desktop::compositor::logicalFor(content.width, scale_),
                               desktop::compositor::logicalFor(content.height, scale_), scale_);
    placements.push_back({identifier, frame, content, scale_});
  }

  // The seat is told last, because which window is being pointed at is a question about where the
  // windows ended up.
  std::vector<Delivery> deliveries;
  seat_.place(std::move(placements), deliveries);
  deliver(deliveries);

  // And the frames after that, because which one is active is what the seat has just decided.
  redecorate();
}

void Screen::redecorate() {
  for (auto &entry : windows_) {
    auto identifier = entry.service->identifier();

    Chrome chrome;
    chrome.title = entry.service->title();
    chrome.active = identifier == seat_.focus();
    chrome.maximized = layout_.maximized(identifier);
    chrome.pressed = identifier == pressedWindow_ ? pressed_ : Part::kNone;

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

  scene_.attach({pixels_, width, height, stride, scale_}, title_.get());
  seat_.attach(width, height, scale_);
  layout_.resize(desktop::compositor::logicalFor(width, scale_),
                 desktop::compositor::logicalFor(height, scale_));
  arrange();

  return true;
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

    auto window = screen_.createWindow(context.params().getTitle().cStr());
    if (!window.isValid()) {
      context.fail(desktop::SystemCallError::kNoMemory);
      co_return;
    }

    context.handles.window = window;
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

  Screen screen(executor);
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

  desktop::base::logInfo("%s is composing a %u by %u logical screen at a scale of %u/120.", argv[0],
                         screen.layout().width(), screen.layout().height(), screen.scale());

  CompositorService compositor(screen);
  ProviderImplementation answering(executor, compositor);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();

  executor.spawn(watchDisplay(display, screen, screen.generation()));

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
