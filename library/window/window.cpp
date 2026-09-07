/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Drawing into a window
 *   Desktop Window Library
 **********************************************************/
#include <base/channel.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <exception>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <utility>
#include <window.capnp.h>
#include <window.rpc.h>
#include <window/window.h>

namespace desktop::window {

// The channels and the two clients over them. Kept out of the header so that a program including it
// does not have to have the generated schema, which is the arrangement every other library here
// has.
struct Window::State {
  State(base::Executor &executor, desktop::ChannelHandle compositor, desktop::ChannelHandle window)
      : compositorChannel(compositor), windowChannel(window),
        compositorTransport(executor, compositor, desktop::rpc::Compositor::kInterfaceId),
        windowTransport(executor, window, desktop::rpc::Window::kInterfaceId),
        window(windowTransport) {
    compositorTransport.start();
    windowTransport.start();
  }

  ~State() {
    windowTransport.stop();
    compositorTransport.stop();
  }

  base::Channel compositorChannel;
  base::Channel windowChannel;
  base::rpc::Client compositorTransport;
  base::rpc::Client windowTransport;
  desktop::rpc::Window::Client window;
};

Window::Window(base::Executor &executor) : executor_(executor) {}

Window::~Window() = default;

void Window::stop() {
  if (state_) {
    state_->windowTransport.stop();
    state_->compositorTransport.stop();
  }
}

void Window::close() {
  // The channel going is what destroys the window, so this is said here rather than left to the
  // process exiting: a compositor learns a client has gone from the far end closing, and a client
  // that waited for its own teardown to do that is one whose window is still on the screen.
  state_.reset();
  surface_ = {};
  pages_ = {};
  mapping_ = {};
  buffer_ = 0;
  retired_.clear();
}

base::Async<bool> Window::open(const char *title) {
  auto bootstrap = base::bootstrapChannel();
  if (!bootstrap.isValid()) {
    base::logWarning("Created holding no channel, so there is no compositor to reach.");
    co_return false;
  }

  desktop::ChannelHandle compositor;

  {
    base::rpc::Client transport(executor_, bootstrap, desktop::rpc::ServiceRegistry::kInterfaceId);
    desktop::rpc::ServiceRegistry::Client registry(transport);
    transport.start();

    auto request = registry.openRequest();
    request.setName("windows");

    auto opened = co_await request.send();
    if (opened.ok()) {
      compositor = opened.handles.service;
    }

    transport.stop();
  }

  if (!compositor.isValid()) {
    base::logWarning("Could not reach the compositor.");
    co_return false;
  }

  desktop::ChannelHandle window;

  {
    base::rpc::Client transport(executor_, compositor, desktop::rpc::Compositor::kInterfaceId);
    desktop::rpc::Compositor::Client client(transport);
    transport.start();

    auto request = client.createWindowRequest();
    request.setTitle(title);

    auto made = co_await request.send();
    if (made.ok()) {
      window = made.handles.window;
    } else {
      base::logWarning("The compositor refused a window with %ld.",
                       static_cast<long>(made.status()));
    }

    transport.stop();
  }

  if (!window.isValid()) {
    (void)base::Channel(base::ChannelRef(compositor));
    co_return false;
  }

  state_ = std::make_unique<State>(executor_, compositor, window);

  // The first configuration, which the compositor has already made by placing the window -- so this
  // is answered rather than left pending. Generation zero is what nothing has been told yet, so
  // asking about it is asking for whatever there is.
  co_return co_await reconfigured();
}

base::Async<bool> Window::retire() {
  for (auto entry = retired_.begin(); entry != retired_.end();) {
    auto request = state_->window.releaseRequest();
    request.setBuffer(entry->buffer);

    auto released = co_await request.send();
    if (!released.ok()) {
      // kNotReady is the compositor still showing it, which the next frame settles. Anything else
      // is a buffer that is already gone as far as this is concerned.
      if (released.status() == desktop::SystemCallError::kNotReady) {
        ++entry;
        continue;
      }
    }

    entry = retired_.erase(entry);
  }

  co_return retired_.empty();
}

base::Async<bool> Window::take() {
  auto width = configuration_.pixelWidth();
  auto height = configuration_.pixelHeight();

  if (width == 0 || height == 0) {
    base::logWarning("A window of no size has nothing to draw into.");
    co_return false;
  }

  // Before asking for another, because a window may hold only so many and one that resized twice
  // without drawing would otherwise run out of them.
  (void)co_await retire();

  auto request = state_->window.acquireRequest();
  request.setWidth(width);
  request.setHeight(height);

  auto acquired = co_await request.send();
  if (!acquired.ok()) {
    base::logWarning("The compositor refused a %ux%u buffer with %ld.", width, height,
                     static_cast<long>(acquired.status()));
    co_return false;
  }

  auto extent = static_cast<size_t>(acquired.results().getSize());
  auto stride = acquired.results().getStride();
  auto identifier = acquired.results().getBuffer();

  base::Pageset pages;
  base::Vmar mapping;
  uint32_t *pixels = nullptr;

  try {
    pages = base::Pageset(base::PagesetRef(acquired.handles.pages, extent));
    mapping = base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
    pixels = reinterpret_cast<uint32_t *>(
        mapping.map(pages, extent, desktop::MemoryPermissions::kReadWrite,
                    desktop::MemoryCache::kWriteBack, 0, mapping.start()));
  } catch (const std::exception &thrown) {
    base::logWarning("Could not map a window buffer: %s.", thrown.what());
    co_return false;
  }

  // The one this replaces goes back at the next attempt: the compositor is still showing it, and
  // will refuse to take it until something else has been committed.
  if (buffer_ != 0) {
    retired_.push_back(Retired{buffer_, std::move(pages_), std::move(mapping_)});
  }

  pages_ = std::move(pages);
  mapping_ = std::move(mapping);
  buffer_ = identifier;
  surface_ = {pixels, width, height, stride};

  co_return true;
}

base::Async<bool> Window::reconfigured() {
  if (!state_) {
    co_return false;
  }

  auto request = state_->window.configureRequest();
  request.setSince(configuration_.generation);

  auto answered = co_await request.send();
  if (!answered.ok()) {
    base::logWarning("Asking the compositor what to be failed with %ld.",
                     static_cast<long>(answered.status()));
    co_return false;
  }

  configuration_ = {answered.results().getWidth(), answered.results().getHeight(),
                    answered.results().getScale(), answered.results().getGeneration()};

  co_return co_await take();
}

namespace {

Input kindOf(::InputKind kind) {
  switch (kind) {
  case ::InputKind::KEY:
    return Input::kKey;
  case ::InputKind::MOTION:
    return Input::kMotion;
  case ::InputKind::BUTTON:
    return Input::kButton;
  case ::InputKind::SCROLL:
    return Input::kScroll;
  case ::InputKind::ENTER:
    return Input::kEnter;
  case ::InputKind::LEAVE:
    return Input::kLeave;
  case ::InputKind::FOCUSED:
    return Input::kFocused;
  case ::InputKind::UNFOCUSED:
    return Input::kUnfocused;
  case ::InputKind::CLOSE:
    return Input::kClose;
  }

  return Input::kMotion;
}
} // namespace

base::Async<bool> Window::input(std::vector<Event> &into) {
  into.clear();

  if (!state_) {
    co_return false;
  }

  auto request = state_->window.inputRequest();
  request.setCount(64);

  auto received = co_await request.send();
  if (!received.ok()) {
    base::logWarning("Reading this window's input failed with %ld.",
                     static_cast<long>(received.status()));
    co_return false;
  }

  for (auto event : received.results().getEvents()) {
    Event carried;
    carried.kind = kindOf(event.getKind());
    carried.x = event.getX();
    carried.y = event.getY();
    carried.key = static_cast<uint16_t>(event.getKey());
    carried.keyAction = static_cast<uint8_t>(event.getKeyAction());
    carried.button = static_cast<uint16_t>(event.getButton());
    carried.buttonAction = static_cast<uint8_t>(event.getButtonAction());
    carried.scrollVertical = event.getScrollVertical();
    carried.scrollHorizontal = event.getScrollHorizontal();
    into.push_back(carried);
  }

  co_return true;
}

base::Async<bool> Window::commit(const Rectangle *damage, size_t count) {
  if (!state_ || buffer_ == 0) {
    co_return false;
  }

  auto request = state_->window.commitRequest();
  request.setBuffer(buffer_);
  request.setScale(configuration_.scale);
  request.setGeneration(configuration_.generation);

  auto rectangles = request.initDamage(static_cast<unsigned>(count));
  for (unsigned index = 0; index < rectangles.size(); ++index) {
    rectangles[index].setX(damage[index].x);
    rectangles[index].setY(damage[index].y);
    rectangles[index].setWidth(damage[index].width);
    rectangles[index].setHeight(damage[index].height);
  }

  auto shown = co_await request.send();
  if (!shown.ok()) {
    base::logWarning("Showing a frame failed with %ld.", static_cast<long>(shown.status()));
    co_return false;
  }

  // What came back is what this may draw into next, which for one buffer is the one it already
  // has. A program that keeps two reads this instead of assuming.
  co_return true;
}
} // namespace desktop::window
