/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Drawing into a window
 *   Desktop Window Library
 **********************************************************/
#include "buffer-state.h"
#include "color.h"
#include "restore.h"
#include "status.h"
#include <algorithm>
#include <base/channel.h>
#include <base/files.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/thread.h>
#include <base/vmar.h>
#include <cstring>
#include <exception>
#include <mutex>
#include <open/instance.h>
#include <random>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <unistd.h>
#include <utility>
#include <vector>
#include <window.capnp.h>
#include <window.rpc.h>
#include <window/window.h>

namespace desktop::window {

struct Window::State {
  State(base::Executor &executor, base::Channel channel)
      : windowTransport(executor, std::move(channel), desktop::rpc::Window::kInterfaceId),
        window(windowTransport) {
    windowTransport.start();
  }
  ~State() { windowTransport.stop(); }

  base::rpc::Client windowTransport;
  desktop::rpc::Window::Client window;
  // Attached buffers released since Window::released was last called.
  std::vector<uint32_t> released;
};

namespace {
// A thread drawing a frame has a deadline, the compositor's next pass, so it runs in the
// interactive latency class while it holds one: from acquire until the frame is committed or
// dropped. Otherwise it is in whatever class it had before, which may be one the program chose.
// Counted, since a thread may hold frames of several windows at once. See services/windows.md,
// Client frames.
struct Drawing {
  unsigned frames = 0;
  ThreadLatency before = ThreadLatency::kNormal;
};
thread_local Drawing drawing;

// Counts a lease in the calling thread's drawing, which `drawer` then names.
void startDrawing(Drawing *&drawer) {
  if (drawer) {
    return;
  }
  drawer = &drawing;
  if (drawing.frames++) {
    return;
  }
  auto before = ThreadLatency::kNormal;
  if (base::threadGetLatency(&before) != SystemCallError::kSuccess) {
    before = ThreadLatency::kNormal;
  }
  drawing.before = before;
  if (before != ThreadLatency::kInteractive) {
    (void)base::threadSetLatency(ThreadLatency::kInteractive);
  }
}

// Ends a lease's part in its thread's drawing. A class is set only for the calling thread, so a
// lease ended on another thread leaves the count alone, and the thread that acquired it
// interactive.
void stopDrawing(Drawing *&drawer) {
  if (std::exchange(drawer, nullptr) != &drawing || !drawing.frames) {
    return;
  }
  if (!--drawing.frames && drawing.before != ThreadLatency::kInteractive) {
    (void)base::threadSetLatency(drawing.before);
  }
}
} // namespace

struct Frame::Storage {
  uint32_t identifier = 0;
  // What it holds: pixels, in `surface`, or video samples, in `planes`, `width` by `height` either
  // way.
  uint32_t width = 0;
  uint32_t height = 0;
  std::optional<Samples> samples;
  Surface surface;
  Planes planes;
  BufferState ownership;
  base::Pageset pages;
  base::Vmar mapping;
  base::Pageset chromaPages;
  base::Vmar chromaMapping;
  // The drawing a lease of it counts in, from acquire until it is committed or dropped.
  Drawing *drawer = nullptr;

  // Whether it holds what an acquisition asks for.
  bool holds(uint32_t across, uint32_t down, const std::optional<Samples> &wanted,
             bool translucent) const {
    return width == across && height == down && samples == wanted &&
           (samples || surface.premultiplied == translucent);
  }
};

Frame::Frame() = default;
Frame::Frame(std::shared_ptr<Storage> storage, Configuration configuration, uint32_t age)
    : storage_(std::move(storage)), configuration_(configuration), age_(age) {
  startDrawing(storage_->drawer);
}
Frame::~Frame() { discard(); }
Frame::Frame(Frame &&) noexcept = default;
Frame &Frame::operator=(Frame &&other) noexcept {
  if (this != &other) {
    discard();
    storage_ = std::move(other.storage_);
    configuration_ = other.configuration_;
    age_ = other.age_;
  }
  return *this;
}
void Frame::discard() {
  if (storage_) {
    storage_->ownership.discard();
    stopDrawing(storage_->drawer);
    storage_.reset();
  }
}
bool Frame::valid() const { return storage_ && storage_->ownership.writable(); }
Surface Frame::surface() const { return valid() ? storage_->surface : Surface{}; }
Planes Frame::planes() const { return valid() ? storage_->planes : Planes{}; }

namespace {
// The program's ordinary windows, oldest first, which an opening of its single instance brings the
// newest of forward unless the program handles openings itself.
std::mutex windowsMutex;
std::vector<Window *> &ordinaryWindows() {
  static auto *windows = new std::vector<Window *>;
  return *windows;
}

void forgetWindow(Window *window) {
  std::lock_guard lock(windowsMutex);
  std::erase(ordinaryWindows(), window);
}

base::Task bringNewestForward() {
  Window *newest = nullptr;
  {
    std::lock_guard lock(windowsMutex);
    for (auto *window : ordinaryWindows()) {
      if (window->valid()) {
        newest = window;
      }
    }
  }
  if (newest) {
    (void)co_await newest->activate();
  }
}

// Joins the program's application's instance as it opens its first ordinary window, as Haiku's
// BApplication registers each application, so declaring `"instances": "single"` is enough: a copy
// started while the instance runs hands it the opening and ends here, before any window shows, and
// the instance then has each later opening bring its newest window forward, unless the program
// set a handler of its own. See services/open.md#single-instances.
void joinInstance(base::Executor &executor) {
  if (open::join().delivered) {
    base::logInfo("Handed this opening to the application's running instance, and ended.");
    _exit(0);
  }
  open::follow(
      executor, [&executor](open::Opening) { executor.spawn(bringNewestForward()); }, false);
}

// The id of the window this program was opened to come back to, for its first ordinary window.
std::string takeRestoring() {
  static bool taken = false;
  std::lock_guard lock(windowsMutex);
  return std::exchange(taken, true) ? std::string() : open::restoring();
}
} // namespace

Window::Window(base::Executor &executor) : executor_(executor) {}
Window::~Window() { forgetWindow(this); }
bool Window::valid() const { return state_ && !stopped_; }

void Window::stop() {
  stopped_ = true;
  if (state_) {
    state_->windowTransport.stop();
  }
}

void Window::close() {
  forgetWindow(this);
  state_.reset();
  buffers_.clear();
  commits_ = 0;
  configuration_ = {};
}

namespace {
::WindowRole roleOf(Role role) {
  switch (role) {
  case Role::kPanel:
    return ::WindowRole::PANEL;
  case Role::kOverlay:
    return ::WindowRole::OVERLAY;
  case Role::kTrusted:
    return ::WindowRole::TRUSTED;
  case Role::kLock:
    return ::WindowRole::LOCK;
  case Role::kTiled:
    break;
  }

  return ::WindowRole::TILED;
}

::Presentation presentationOf(Presentation presentation) {
  switch (presentation) {
  case Presentation::kFullscreen:
    return ::Presentation::FULLSCREEN;
  case Presentation::kFloating:
    return ::Presentation::FLOATING;
  case Presentation::kNormal:
    break;
  }

  return ::Presentation::NORMAL;
}

::PopupPlacement placementOf(PopupPlacement placement) {
  switch (placement) {
  case PopupPlacement::kRight:
    return ::PopupPlacement::RIGHT;
  case PopupPlacement::kLeft:
    return ::PopupPlacement::LEFT;
  case PopupPlacement::kBelow:
    break;
  }

  return ::PopupPlacement::BELOW;
}
} // namespace

base::Async<bool> Window::open(const char *title, Role role, Presentation presentation,
                               uint32_t placement, std::string entry, std::string restore) {
  if (role != Role::kTiled) {
    co_return co_await create(title, role, presentation, 0);
  }
  joinInstance(executor_);
  auto restoring = takeRestoring();
  restoreId_ = restore.empty() ? restoring : std::move(restore);
  if (!co_await create(title, role, presentation, 0, placement, std::move(entry), restoreId_)) {
    co_return false;
  }
  std::lock_guard lock(windowsMutex);
  ordinaryWindows().push_back(this);
  co_return true;
}

base::Async<bool> Window::openPanel(const char *title, uint32_t output) {
  co_return co_await create(title, Role::kPanel, Presentation::kNormal, output);
}

base::Async<bool> Window::create(const char *title, Role role, Presentation presentation,
                                 uint32_t output, uint32_t placement, std::string entry,
                                 std::string restore) {
  if (state_ || acquiring_) {
    co_return false;
  }
  stopped_ = false;
  co_return co_await attach(co_await make(executor_, title, role, presentation, output, placement,
                                          std::move(entry), std::move(restore)));
}

base::Async<base::Channel> Window::makeWindow(base::Executor &executor, const char *title) {
  return make(executor, title, Role::kTiled, Presentation::kFloating, 0, 0, {}, {});
}

base::Async<base::Channel> Window::make(base::Executor &executor, const char *title, Role role,
                                        Presentation presentation, uint32_t output,
                                        uint32_t placement, std::string entry,
                                        std::string restore) {
  if (!base::bootstrapChannel().isValid()) {
    base::logWarning("No bootstrap channel; cannot reach the compositor.");
    co_return base::Channel();
  }

  base::Channel compositor;
  if (auto opened = co_await base::openService(executor, "windows"); opened.ok()) {
    compositor = opened.handles.service.take();
  }

  if (!compositor.valid()) {
    base::logWarning("Could not reach the compositor.");
    co_return base::Channel();
  }

  base::Channel window;

  {
    base::rpc::Client transport(executor, std::move(compositor),
                                desktop::rpc::Compositor::kInterfaceId);
    desktop::rpc::Compositor::Client client(transport);
    transport.start();

    auto request = client.createWindowRequest();
    request.setTitle(title);
    request.setRole(roleOf(role));
    request.setPresentation(presentationOf(presentation));
    request.setOutput(output);
    request.setPlacement(placement);
    request.setEntry(entry.c_str());
    request.setRestore(restore.c_str());

    auto made = co_await request.send();
    if (made.ok()) {
      window = made.handles.window.take();
    } else {
      base::logWarning("The compositor refused a window with %ld.",
                       static_cast<long>(made.status()));
    }

    transport.stop();
  }

  co_return window;
}

base::Async<bool> Window::attach(base::Channel channel) {
  if (state_ || acquiring_ || !channel.valid()) {
    co_return false;
  }
  stopped_ = false;
  state_ = std::make_unique<State>(executor_, std::move(channel));
  if (!co_await configure(0)) {
    stop();
    co_return false;
  }
  co_return true;
}

base::Async<bool> Window::retire(uint32_t width, uint32_t height, std::optional<Samples> samples) {
  for (size_t index = 0; index < buffers_.size();) {
    auto buffer = buffers_[index];
    if (!buffer->ownership.available() ||
        buffer->holds(width ? width : configuration_.pixelWidth(),
                      height ? height : configuration_.pixelHeight(), samples, translucent_)) {
      ++index;
      continue;
    }
    auto request = state_->window.releaseRequest();
    request.setBuffer(buffer->identifier);
    auto released = co_await request.send();
    if (!released.ok()) {
      co_return false;
    }
    buffers_.erase(buffers_.begin() + index);
  }
  co_return true;
}

namespace {
::SampleMatrix matrixOf(const Samples &samples) {
  return samples.matrix == Samples::Matrix::kBt601    ? ::SampleMatrix::BT601
         : samples.matrix == Samples::Matrix::kBt2020 ? ::SampleMatrix::BT2020
                                                      : ::SampleMatrix::BT709;
}
} // namespace

base::Async<uint32_t> Window::attachSamples(int descriptor, const GpuSamples &layout,
                                            SystemCallError *error) {
  auto failed = [error](SystemCallError why) {
    if (error) {
      *error = why;
    }
    return 0u;
  };
  const auto *files = base::fileOperations();
  Handle held;
  Handle chroma;
  HandleRights rights;
  if (!valid() || !files || !files->readHandle || files->readHandle(descriptor, &held, &rights)) {
    co_return failed(SystemCallError::kInvalid);
  }
  auto request = state_->window.attachRequest();
  request.handles.resource = base::Channel(ChannelHandle(static_cast<uint64_t>(held)));
  if (layout.chromaMemory >= 0) {
    if (files->readHandle(layout.chromaMemory, &chroma, &rights)) {
      co_return failed(SystemCallError::kInvalid);
    }
    request.handles.chroma = base::Channel(ChannelHandle(static_cast<uint64_t>(chroma)));
  }
  request.setWidth(layout.width);
  request.setHeight(layout.height);
  request.setFormat(layout.samples.tenBits ? ::PixelFormat::P010 : ::PixelFormat::NV12);
  request.setStride(layout.stride);
  request.setOffset(layout.offset);
  request.setModifier(layout.modifier);
  auto planes = request.initPlanes(1);
  planes[0].setOffset(layout.chromaOffset);
  planes[0].setPitch(layout.chromaStride);
  request.setMatrix(matrixOf(layout.samples));
  request.setFullRange(layout.samples.fullRange);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    co_return failed(answer.status());
  }
  co_return answer.results().getBuffer();
}

base::Async<uint32_t> Window::attachPixels(base::Channel resource, GpuPixels layout,
                                           SystemCallError *error) {
  if (!valid() || !resource.valid()) {
    if (error) {
      *error = SystemCallError::kInvalid;
    }
    co_return 0;
  }
  auto request = state_->window.attachRequest();
  request.handles.resource = std::move(resource);
  request.setWidth(layout.width);
  request.setHeight(layout.height);
  request.setFormat(layout.tenBits       ? ::PixelFormat::XRGB2101010
                    : layout.translucent ? ::PixelFormat::ARGB8888
                                         : ::PixelFormat::XRGB8888);
  request.setStride(layout.stride);
  request.setOffset(layout.offset);
  request.setModifier(layout.modifier);
  auto planes = request.initPlanes(static_cast<unsigned>(layout.planes.size()));
  for (unsigned index = 0; index < planes.size(); ++index) {
    planes[index].setOffset(layout.planes[index].offset);
    planes[index].setPitch(layout.planes[index].pitch);
  }
  auto answer = co_await request.send();
  if (!answer.ok()) {
    if (error) {
      *error = answer.status();
    }
    co_return 0;
  }
  co_return answer.results().getBuffer();
}

base::Async<bool> Window::release(uint32_t attached) {
  if (!valid()) {
    co_return false;
  }
  auto request = state_->window.releaseRequest();
  request.setBuffer(attached);
  auto answer = co_await request.send();
  co_return answer.ok();
}

base::Async<Frame> Window::acquire() { return acquire(0, 0); }

base::Async<Frame> Window::acquire(uint32_t width, uint32_t height) {
  return acquireAs(width, height, std::nullopt);
}

base::Async<Frame> Window::acquire(uint32_t width, uint32_t height, Samples samples) {
  return acquireAs(width, height, samples);
}

namespace {
// Maps `size` bytes of a buffer's pages writable, or returns null.
uint8_t *mapBuffer(const base::Pageset &pages, base::Vmar &mapping, uint64_t size) {
  if (!size || size > SIZE_MAX) {
    return nullptr;
  }
  try {
    mapping = base::Vmar::reserve(desktop::kCurrentAddressSpace, size);
    return reinterpret_cast<uint8_t *>(
        mapping.map(pages, size, desktop::MemoryPermissions::kReadWrite,
                    desktop::MemoryCache::kWriteBack, 0, mapping.start()));
  } catch (const std::exception &thrown) {
    base::logError("Could not map a window buffer: %s.", thrown.what());
    return nullptr;
  }
}
} // namespace

base::Async<Frame> Window::acquireAs(uint32_t width, uint32_t height,
                                     std::optional<Samples> samples) {
  if (!valid() || acquiring_) {
    co_return Frame{};
  }

  for (const auto &buffer : buffers_) {
    if (buffer->ownership.busy()) {
      co_return Frame{};
    }
  }
  acquiring_ = true;
  struct Reset {
    bool &flag;
    ~Reset() { flag = false; }
  } reset{acquiring_};

  for (;;) {
    if (!co_await retire(width, height, samples) || !valid()) {
      co_return Frame{};
    }
    auto configuration = configuration_;
    auto across = width ? width : configuration.pixelWidth();
    auto down = height ? height : configuration.pixelHeight();
    for (auto &buffer : buffers_) {
      if (buffer->holds(across, down, samples, translucent_) && buffer->ownership.acquire()) {
        co_return Frame(buffer, configuration,
                        buffer->ownership.age(commits_, configuration.generation));
      }
    }

    auto request = state_->window.acquireRequest();
    request.setWidth(across);
    request.setHeight(down);
    if (samples) {
      request.setFormat(samples->tenBits ? ::PixelFormat::P010 : ::PixelFormat::NV12);
      request.setMatrix(matrixOf(*samples));
      request.setFullRange(samples->fullRange);
    } else {
      request.setFormat(translucent_ ? ::PixelFormat::ARGB8888 : ::PixelFormat::XRGB8888);
    }
    auto acquired = co_await request.send();
    if (!acquired.ok()) {
      co_return Frame{};
    }

    auto buffer = std::make_shared<Frame::Storage>();
    buffer->identifier = acquired.results().getBuffer();
    buffer->width = across;
    buffer->height = down;
    buffer->samples = samples;
    auto stride = acquired.results().getStride();
    buffer->pages = base::Pageset(acquired.handles.pages.release());

    // Mapping fails unless the pages cover every row.
    bool mapped = false;
    if (samples) {
      auto bytes = samples->tenBits ? 2u : 1u;
      auto chromaStride = acquired.results().getChromaStride();
      buffer->chromaPages = base::Pageset(acquired.handles.chroma.release());
      auto chromaDown = (down + 1) / 2;
      if (stride >= uint64_t(across) * bytes &&
          chromaStride >= uint64_t((across + 1) / 2) * 2 * bytes && buffer->chromaPages.valid()) {
        auto *luma = mapBuffer(buffer->pages, buffer->mapping, uint64_t(stride) * down);
        auto *chroma = luma ? mapBuffer(buffer->chromaPages, buffer->chromaMapping,
                                        uint64_t(chromaStride) * chromaDown)
                            : nullptr;
        if (chroma) {
          buffer->planes = {luma, stride, chroma, chromaStride, across, down};
          mapped = true;
        }
      }
    } else if (stride >= uint64_t(across) * 4) {
      if (auto *pixels = mapBuffer(buffer->pages, buffer->mapping, uint64_t(stride) * down)) {
        buffer->surface = {reinterpret_cast<uint32_t *>(pixels), across, down, stride,
                           translucent_};
        mapped = true;
      }
    }
    if (!mapped) {
      auto release = state_->window.releaseRequest();
      release.setBuffer(buffer->identifier);
      (void)co_await release.send();
      co_return Frame{};
    }
    buffers_.push_back(buffer);
    if (!valid()) {
      co_return Frame{};
    }
    if (configuration.generation != configuration_.generation) {
      continue;
    }
    (void)buffer->ownership.acquire();
    co_return Frame(buffer, configuration, 0);
  }
}

base::Async<bool> Window::configure(uint32_t since) {
  if (!valid()) {
    co_return false;
  }
  auto request = state_->window.configureRequest();
  request.setSince(since);
  auto answered = co_await request.send();
  if (!answered.ok() || !valid()) {
    co_return false;
  }
  auto generation = answered.results().getGeneration();
  // A concurrent watch or refresh may already have delivered a newer configuration.
  if (configuration_.generation == 0 ||
      static_cast<int32_t>(generation - configuration_.generation) > 0) {
    auto results = answered.results();
    configuration_ = {results.getWidth(),
                      results.getHeight(),
                      results.getScale(),
                      generation,
                      results.getFullscreen(),
                      results.getLargestWidth(),
                      results.getLargestHeight(),
                      results.getResized(),
                      primariesOf(results.getColor()),
                      results.getRefreshMillihertz(),
                      results.getSlowestRefreshMillihertz(),
                      results.getHeadroom()};
  }
  co_return true;
}

base::Async<bool> Window::openDialog(Window &dialog, const char *title, bool modeless) {
  if (!state_ || dialog.state_ || dialog.acquiring_) {
    co_return false;
  }

  auto request = state_->window.dialogRequest();
  request.setTitle(title);
  request.setModeless(modeless);
  auto made = co_await request.send();
  if (!made.ok()) {
    base::logWarning("The compositor refused a dialog with %ld.", static_cast<long>(made.status()));
    co_return false;
  }

  co_return co_await dialog.attach(made.handles.window.take());
}

base::Async<base::Channel> Window::makeDialog(const char *title) {
  if (!state_) {
    co_return base::Channel();
  }

  auto request = state_->window.dialogRequest();
  request.setTitle(title);
  auto made = co_await request.send();
  if (!made.ok()) {
    base::logWarning("The compositor refused a dialog with %ld.", static_cast<long>(made.status()));
    co_return base::Channel();
  }
  co_return made.handles.window.take();
}

base::Async<bool> Window::openPopup(Window &popup, PopupArea anchor, uint32_t width,
                                    uint32_t height, PopupArea *granted, bool tooltip,
                                    PopupPlacement placement) {
  if (!state_ || popup.state_ || popup.acquiring_) {
    co_return false;
  }
  auto request = state_->window.popupRequest();
  request.setX(anchor.x);
  request.setY(anchor.y);
  request.setAnchorWidth(anchor.width);
  request.setAnchorHeight(anchor.height);
  request.setWidth(width);
  request.setHeight(height);
  request.setTooltip(tooltip);
  request.setPlacement(placementOf(placement));
  auto made = co_await request.send();
  if (!made.ok()) {
    base::logWarning("The compositor refused a popup with %ld.", static_cast<long>(made.status()));
    co_return false;
  }
  if (granted) {
    *granted = {made.results().getX(), made.results().getY(), made.results().getWidth(),
                made.results().getHeight()};
  }
  co_return co_await popup.attach(made.handles.window.take());
}

base::Async<bool> Window::placePopup(PopupArea anchor, uint32_t width, uint32_t height,
                                     PopupArea *granted, PopupPlacement placement) {
  if (!state_) {
    co_return false;
  }
  auto request = state_->window.placePopupRequest();
  request.setX(anchor.x);
  request.setY(anchor.y);
  request.setAnchorWidth(anchor.width);
  request.setAnchorHeight(anchor.height);
  request.setWidth(width);
  request.setHeight(height);
  request.setPlacement(placementOf(placement));
  auto placed = co_await request.send();
  if (!placed.ok()) {
    co_return false;
  }
  if (granted) {
    *granted = {placed.results().getX(), placed.results().getY(), placed.results().getWidth(),
                placed.results().getHeight()};
  }
  co_return true;
}

base::Async<bool> Window::setPopupShown(bool shown, PopupArea *granted) {
  if (!state_) {
    co_return false;
  }
  auto request = state_->window.setPopupShownRequest();
  request.setShown(shown);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    co_return false;
  }
  if (granted) {
    *granted = {answer.results().getX(), answer.results().getY(), answer.results().getWidth(),
                answer.results().getHeight()};
  }
  co_return true;
}

base::Async<bool> Window::openHud(Window &hud, uint32_t width, uint32_t height,
                                  HudPlacement placement, bool interactive, PopupArea *granted,
                                  uint32_t over) {
  if (!state_ || hud.state_ || hud.acquiring_) {
    co_return false;
  }
  auto request = state_->window.hudRequest();
  request.setWidth(width);
  request.setHeight(height);
  request.setPlacement(placement == HudPlacement::kNotification  ? ::HudPlacement::NOTIFICATION
                       : placement == HudPlacement::kOver        ? ::HudPlacement::OVER
                       : placement == HudPlacement::kToast       ? ::HudPlacement::TOAST
                       : placement == HudPlacement::kLockedToast ? ::HudPlacement::LOCKED_TOAST
                       : placement == HudPlacement::kCaret       ? ::HudPlacement::CARET
                                                                 : ::HudPlacement::LAUNCHER);
  request.setInteractive(interactive);
  request.setOver(over);
  auto made = co_await request.send();
  if (!made.ok()) {
    base::logWarning("The compositor refused a HUD surface with %ld.",
                     static_cast<long>(made.status()));
    co_return false;
  }
  if (granted) {
    *granted = {made.results().getX(), made.results().getY(), made.results().getWidth(),
                made.results().getHeight()};
  }
  co_return co_await hud.attach(made.handles.window.take());
}

base::Async<bool> Window::setWorkspaceTargets(std::span<const WorkspaceTarget> targets) {
  if (!state_ || targets.size() > kMaximumWorkspaceTargets) {
    co_return false;
  }
  auto request = state_->window.setWorkspaceTargetsRequest();
  auto list = request.initTargets(static_cast<unsigned>(targets.size()));
  for (unsigned index = 0; index < targets.size(); ++index) {
    const auto &target = targets[index];
    auto entry = list[index];
    entry.setWorkspace(target.workspace);
    entry.setX(target.area.x);
    entry.setY(target.area.y);
    entry.setWidth(target.area.width);
    entry.setHeight(target.area.height);
  }
  auto answer = co_await request.send();
  if (!answer.ok()) {
    base::logWarning("The compositor refused the workspace targets with %ld.",
                     static_cast<long>(answer.status()));
    co_return false;
  }
  co_return true;
}

base::Async<bool> Window::setCommands(std::span<const Command> commands) {
  if (!state_ || commands.size() > kMaximumCommands) {
    co_return false;
  }
  auto request = state_->window.setCommandsRequest();
  auto list = request.initCommands(static_cast<unsigned>(commands.size()));
  for (unsigned index = 0; index < commands.size(); ++index) {
    const auto &command = commands[index];
    auto entry = list[index];
    auto text = [](const std::string &value) {
      return capnp::Text::Reader(value.data(), value.size());
    };
    entry.setId(text(command.id));
    entry.setTitle(text(command.title));
    auto keywords = entry.initKeywords(static_cast<unsigned>(command.keywords.size()));
    for (unsigned each = 0; each < keywords.size(); ++each) {
      keywords.set(each, text(command.keywords[each]));
    }
    entry.setKeys(text(command.keys));
    entry.setEnabled(command.enabled);
    entry.setToggle(command.checked.has_value());
    entry.setChecked(command.checked.value_or(false));
    entry.setDestructive(command.destructive);
    entry.setMenu(text(command.menu));
    entry.setSeparated(command.separated);
    entry.setRadio(command.radio);
  }
  auto answer = co_await request.send();
  if (!answer.ok()) {
    base::logWarning("The compositor refused the window's commands with %ld.",
                     static_cast<long>(answer.status()));
    co_return false;
  }
  co_return true;
}

base::Async<std::optional<StatusState>> Window::setStatus(Status status) {
  if (!state_ || problemOf(status) != StatusProblem::kNone) {
    co_return std::nullopt;
  }
  auto request = state_->window.setStatusRequest();
  write(status, request.initStatus());
  auto answer = co_await request.send();
  if (!answer.ok()) {
    base::logWarning("The compositor refused the window's status with %ld.",
                     static_cast<long>(answer.status()));
    co_return std::nullopt;
  }
  co_return static_cast<StatusState>(answer.results().getShown());
}

base::Async<bool> Window::setRestore(Restore restore, bool *kept) {
  if (restore.id.empty()) {
    restore.id = restoreId();
  }
  if (!acceptable(restore)) {
    co_return false;
  }
  restoreId_ = restore.id;
  co_return co_await tellRestore(std::move(restore), kept);
}

base::Async<bool> Window::forgetRestore() { co_return co_await tellRestore({}); }

base::Async<bool> Window::tellRestore(Restore restore, bool *kept) {
  if (!state_) {
    co_return false;
  }
  auto request = state_->window.setRestoreRequest();
  write(restore, request.initRestore());
  auto answer = co_await request.send();
  if (!answer.ok()) {
    base::logWarning("The compositor refused how the window is restored with %ld.",
                     static_cast<long>(answer.status()));
  } else if (kept) {
    *kept = answer.results().getKept();
  }
  co_return answer.ok();
}

base::Async<std::optional<std::vector<std::string>>> Window::asleep() {
  if (!state_) {
    co_return std::nullopt;
  }
  auto answer = co_await state_->window.asleepRequest().send();
  if (!answer.ok()) {
    co_return std::nullopt;
  }
  std::vector<std::string> ids;
  for (auto id : answer.results().getIds()) {
    ids.emplace_back(id.cStr());
  }
  co_return ids;
}

const std::string &Window::restoreId() {
  if (restoreId_.empty()) {
    std::random_device random;
    char id[33];
    std::snprintf(id, sizeof(id), "%08x%08x%08x%08x", random(), random(), random(), random());
    restoreId_ = id;
  }
  return restoreId_;
}

base::Async<bool> Window::openMenu(Window &menu, uint32_t width, uint32_t height,
                                   PopupArea *granted) {
  if (!state_ || menu.state_ || menu.acquiring_) {
    co_return false;
  }
  auto request = state_->window.menuRequest();
  request.setWidth(width);
  request.setHeight(height);
  auto made = co_await request.send();
  if (!made.ok()) {
    base::logWarning("The compositor refused a menu with %ld.", static_cast<long>(made.status()));
    co_return false;
  }
  if (granted) {
    *granted = {made.results().getX(), made.results().getY(), made.results().getWidth(),
                made.results().getHeight()};
  }
  co_return co_await menu.attach(made.handles.window.take());
}

base::Async<bool> Window::setSize(uint32_t width, uint32_t height, uint32_t *grantedWidth,
                                  uint32_t *grantedHeight) {
  if (!state_) {
    co_return false;
  }

  auto request = state_->window.setSizeRequest();
  request.setWidth(width);
  request.setHeight(height);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    co_return false;
  }

  if (grantedWidth) {
    *grantedWidth = answer.results().getWidth();
  }
  if (grantedHeight) {
    *grantedHeight = answer.results().getHeight();
  }
  co_return true;
}

base::Async<bool> Window::setFullscreen(bool enabled, bool *fullscreen) {
  if (!state_) {
    co_return false;
  }

  auto request = state_->window.setFullscreenRequest();
  request.setEnabled(enabled);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    co_return false;
  }

  if (fullscreen) {
    *fullscreen = answer.results().getFullscreen();
  }
  co_return true;
}

base::Async<bool> Window::activate() {
  if (!state_) {
    co_return false;
  }
  auto answer = co_await state_->window.activateRequest().send();
  co_return answer.ok();
}

base::Async<bool> Window::place(uint32_t placement) {
  if (!state_) {
    co_return false;
  }
  auto request = state_->window.placeRequest();
  request.setPlacement(placement);
  auto answer = co_await request.send();
  co_return answer.ok();
}

base::Async<bool> Window::setGeometry(int32_t x, int32_t y, uint32_t width, uint32_t height,
                                      Rectangle *granted) {
  if (!state_) {
    co_return false;
  }

  auto request = state_->window.setGeometryRequest();
  request.setX(x);
  request.setY(y);
  request.setWidth(width);
  request.setHeight(height);

  auto answer = co_await request.send();
  if (!answer.ok()) {
    co_return false;
  }

  if (granted) {
    *granted = {std::max(answer.results().getX(), 0), std::max(answer.results().getY(), 0),
                answer.results().getWidth(), answer.results().getHeight()};
  }

  co_return true;
}

base::Async<bool> Window::setTitle(std::string_view title) {
  if (!valid() || title.size() > kMaximumTitleBytes) {
    co_return false;
  }
  auto request = state_->window.setTitleRequest();
  std::string owned(title);
  request.setTitle(capnp::Text::Reader(owned.data(), owned.size()));
  auto answer = co_await request.send();
  co_return answer.ok() && valid();
}

// A standard space's primaries, as the compositor names them.
static ::ColorPrimaries primariesOf(Window::Color color) {
  switch (color) {
  case Window::Color::kDisplayP3:
    return ::ColorPrimaries::DISPLAY_P3;
  case Window::Color::kAdobeRgb:
    return ::ColorPrimaries::ADOBE_RGB;
  case Window::Color::kBt2020:
    return ::ColorPrimaries::BT2020;
  default:
    return ::ColorPrimaries::SRGB;
  }
}

base::Async<bool> Window::setColor(Color color) {
  if (!valid()) {
    co_return false;
  }
  auto request = state_->window.setColorRequest();
  auto description = request.initDescription();
  if (color == Color::kPreferred) {
    description.setPreferred();
  } else {
    auto described = description.initDescribed();
    described.getPrimaries().setNamed(primariesOf(color));
    described.getTransfer().setSrgb();
  }
  auto answer = co_await request.send();
  co_return answer.ok() && valid();
}

base::Async<bool> Window::setColor(Color primaries, const Hdr &hdr) {
  if (!valid() || (primaries == Color::kPreferred)) {
    co_return false;
  }
  auto request = state_->window.setColorRequest();
  auto described = request.initDescription().initDescribed();
  described.getPrimaries().setNamed(primariesOf(primaries));
  auto luminances = hdr.curve == Hdr::Curve::kHlg ? described.getTransfer().initHlg()
                                                  : described.getTransfer().initPq();
  luminances.setReferenceWhite(hdr.referenceWhite);
  luminances.setPeak(hdr.peak);
  auto answer = co_await request.send();
  co_return answer.ok() && valid();
}

base::Async<bool> Window::setCursor(std::string_view name) {
  if (!state_) {
    co_return false;
  }

  auto request = state_->window.setCursorRequest();
  // Copied because capnp's Text requires a terminating NUL, which a string_view may lack.
  std::string terminated(name);
  request.setName(terminated.c_str());
  auto answer = co_await request.send();
  co_return answer.ok();
}

base::Async<bool> Window::setCaret(const Rectangle &caret) {
  if (!state_) {
    co_return false;
  }
  auto request = state_->window.setCaretRequest();
  request.setX(caret.x);
  request.setY(caret.y);
  request.setWidth(caret.width);
  request.setHeight(caret.height);
  co_return (co_await request.send()).ok();
}

base::Async<bool> Window::setBackdrop(std::optional<uint32_t> plain) {
  if (!state_) {
    co_return false;
  }
  auto request = state_->window.setBackdropRequest();
  request.setGlass(plain.has_value());
  request.setPlain(plain.value_or(0));
  co_return (co_await request.send()).ok();
}

base::Async<bool> Window::reconfigured() {
  co_return co_await configure(configuration_.generation);
}

base::Async<bool> Window::refreshConfiguration() { co_return co_await configure(0); }

base::Async<bool> Window::setRelativePointer(bool enabled) {
  if (!valid()) {
    co_return false;
  }
  auto request = state_->window.setRelativePointerRequest();
  request.setEnabled(enabled);
  auto answer = co_await request.send();
  co_return answer.ok();
}

base::Async<bool> Window::setCursorImage(std::span<const uint32_t> pixels, uint32_t width,
                                         uint32_t height, uint32_t hotspotX, uint32_t hotspotY,
                                         uint32_t scale) {
  if (!valid() || pixels.size() != size_t{width} * height ||
      pixels.size_bytes() > kMaximumCursorBytes) {
    co_return false;
  }
  auto request = state_->window.setCursorImageRequest();
  request.setWidth(width);
  request.setHeight(height);
  request.setHotspotX(hotspotX);
  request.setHotspotY(hotspotY);
  request.setScale(scale);
  request.setPixels(
      capnp::Data::Reader(reinterpret_cast<const uint8_t *>(pixels.data()), pixels.size_bytes()));
  auto answer = co_await request.send();
  co_return answer.ok();
}

base::Async<bool> Window::setKeyboardCapture(bool enabled) {
  if (!valid()) {
    co_return false;
  }
  auto request = state_->window.setKeyboardCaptureRequest();
  request.setEnabled(enabled);
  auto answer = co_await request.send();
  co_return answer.ok();
}

base::Async<base::Channel> Window::connect() {
  if (!valid()) {
    co_return base::Channel();
  }
  auto answer = co_await state_->window.connectRequest().send();
  if (!answer.ok() || !valid()) {
    co_return base::Channel();
  }
  co_return answer.handles.window.take();
}

base::Async<std::optional<Window::Refreshed>> Window::refreshed() {
  if (!valid()) {
    co_return std::nullopt;
  }
  auto answer = co_await state_->window.refreshedRequest().send();
  if (!answer.ok()) {
    co_return std::nullopt;
  }
  auto results = answer.results();
  co_return Refreshed{results.getRefresh(), results.getRefreshMillihertz()};
}

base::Async<Window::Embedding> Window::embed() {
  if (!valid()) {
    co_return Embedding{};
  }
  auto answer = co_await state_->window.embedRequest().send();
  if (!answer.ok() || !valid()) {
    co_return Embedding{};
  }
  co_return Embedding{answer.handles.channel.take(), answer.results().getSurface()};
}

base::Async<bool> Window::placeEmbedded(uint32_t surface, Rectangle area) {
  if (!valid()) {
    co_return false;
  }
  auto request = state_->window.placeEmbeddedRequest();
  request.setSurface(surface);
  request.setX(area.x);
  request.setY(area.y);
  request.setWidth(area.width);
  request.setHeight(area.height);
  auto answer = co_await request.send();
  co_return answer.ok();
}

base::Async<base::Channel> Window::automation() {
  if (!valid()) {
    co_return base::Channel();
  }
  auto answer = co_await state_->window.automationRequest().send();
  if (!answer.ok() || !valid()) {
    co_return base::Channel();
  }
  co_return answer.handles.automation.take();
}

namespace {
// Puts `items` into `list`, their bytes in the message while they fit kInlineClipboardBytes
// together, and otherwise in a pageset made for them, which `pages` is set to, each at its
// offset. False when the pageset cannot be made.
bool fillClipboardItems(capnp::List<::ClipboardItem>::Builder list,
                        const std::vector<ClipboardItem> &items, base::Pageset &pages) {
  uint64_t bytes = 0;
  for (const auto &item : items) {
    bytes += item.data.size();
  }
  auto inlined = bytes <= kInlineClipboardBytes;
  uint8_t *at = nullptr;
  base::Vmar mapping;
  if (!inlined) {
    try {
      pages = base::Pageset::create(bytes);
      pages.alloc(0, bytes);
      mapping = base::Vmar::reserve(desktop::kCurrentAddressSpace, bytes);
      at = reinterpret_cast<uint8_t *>(
          mapping.map(pages, bytes, desktop::MemoryPermissions::kReadWrite,
                      desktop::MemoryCache::kWriteBack, 0, mapping.start()));
    } catch (const std::exception &thrown) {
      base::logWarning("A copy of %llu bytes could not be offered: %s.",
                       static_cast<unsigned long long>(bytes), thrown.what());
      return false;
    }
  }
  uint64_t offset = 0;
  for (unsigned i = 0; i < items.size(); ++i) {
    // Cap'n Proto requires text storage terminated at size(), which std::string has.
    list[i].setFormat(capnp::Text::Reader(items[i].format.data(), items[i].format.size()));
    const auto &data = items[i].data;
    if (inlined) {
      list[i].setData(
          capnp::Data::Reader(reinterpret_cast<const capnp::byte *>(data.data()), data.size()));
    } else {
      std::memcpy(at + offset, data.data(), data.size());
      list[i].setOffset(offset);
      list[i].setSize(data.size());
      offset += data.size();
    }
  }
  return true;
}

// `size` bytes from `offset` in `pages`, a pageset a reply carried, or false when they cannot be
// mapped.
bool readClipboardPages(const base::Pageset &pages, uint64_t offset, uint64_t size,
                        std::string &into) {
  if (!size) {
    into.clear();
    return true;
  }
  try {
    auto info = pages.info();
    if ((info.pageset.source != desktop::PagesetSource::kAnonymous) ||
        (info.pageset.flags & desktop::kPagesetRevocable) || (offset > info.pageset.size) ||
        (size > info.pageset.size - offset)) {
      return false;
    }
    auto mapping = base::Vmar::reserve(desktop::kCurrentAddressSpace, offset + size);
    auto *at = reinterpret_cast<const char *>(
        mapping.map(pages, offset + size, desktop::MemoryPermissions::kRead,
                    desktop::MemoryCache::kWriteBack, 0, mapping.start()));
    into.assign(at + offset, size);
    return true;
  } catch (const std::exception &thrown) {
    base::logWarning("What the clipboard holds could not be read: %s.", thrown.what());
    return false;
  }
}

::ClipboardKeep keepOf(ClipboardKeep keep) {
  switch (keep) {
  case ClipboardKeep::kHistory:
    return ::ClipboardKeep::HISTORY;
  case ClipboardKeep::kAmend:
    return ::ClipboardKeep::AMEND;
  case ClipboardKeep::kCurrent:
    return ::ClipboardKeep::CURRENT;
  case ClipboardKeep::kSecret:
    return ::ClipboardKeep::SECRET;
  }
  return ::ClipboardKeep::HISTORY;
}
} // namespace

base::Async<bool> Window::writeClipboard(std::string_view text, ClipboardOptions options) {
  std::vector<ClipboardItem> items;
  if (!text.empty()) {
    items.push_back({std::string(kClipboardText), std::string(text)});
  }
  co_return co_await writeClipboard(std::move(items), options);
}
base::Async<bool> Window::writeClipboard(std::vector<ClipboardItem> items,
                                         ClipboardOptions options) {
  size_t bytes = 0;
  for (const auto &item : items) {
    bytes += item.data.size();
  }
  if (!valid() || bytes > kMaximumClipboardBytes || items.size() > kMaximumClipboardFormats) {
    co_return false;
  }
  auto request = state_->window.writeClipboardRequest();
  base::Pageset pages;
  if (!fillClipboardItems(request.initItems(static_cast<unsigned>(items.size())), items, pages)) {
    co_return false;
  }
  if (pages.valid()) {
    request.handles.pages = std::move(pages);
  }
  request.setKeep(keepOf(options.keep));
  request.setExpires(options.expires);
  auto answer = co_await request.send();
  co_return answer.ok() && valid();
}
base::Async<bool> Window::readClipboard(std::string &into) {
  co_return co_await readClipboard(kClipboardText, into);
}
base::Async<bool> Window::readClipboard(std::string_view format, std::string &into) {
  if (!valid()) {
    co_return false;
  }
  auto request = state_->window.readClipboardRequest();
  std::string owned(format);
  request.setFormat(capnp::Text::Reader(owned.data(), owned.size()));
  auto answer = co_await request.send();
  if (!answer.ok() || !valid()) {
    co_return false;
  }
  auto results = answer.results();
  auto size = results.getSize();
  if (size > kMaximumClipboardBytes) {
    co_return false;
  }
  base::Pageset pages = answer.handles.pages.take();
  if (pages.valid()) {
    std::string read;
    if (!readClipboardPages(pages, 0, size, read)) {
      co_return false;
    }
    into = std::move(read);
    co_return true;
  }
  auto data = results.getData();
  if (data.size() > kInlineClipboardBytes) {
    co_return false;
  }
  into.assign(reinterpret_cast<const char *>(data.begin()), data.size());
  co_return true;
}
base::Async<bool> Window::clipboardFormats(std::vector<std::string> &into) {
  std::vector<ClipboardFormat> formats;
  if (!co_await clipboardFormats(formats)) {
    co_return false;
  }
  into.clear();
  for (auto &format : formats) {
    into.push_back(std::move(format.format));
  }
  co_return true;
}
base::Async<bool> Window::clipboardFormats(std::vector<ClipboardFormat> &into,
                                           uint64_t *generation) {
  if (!valid()) {
    co_return false;
  }
  auto answer = co_await state_->window.clipboardFormatsRequest().send();
  if (!answer.ok() || !valid()) {
    co_return false;
  }
  auto results = answer.results();
  auto formats = results.getFormats();
  auto sizes = results.getSizes();
  if ((formats.size() > kMaximumClipboardFormats) || (sizes.size() != formats.size())) {
    co_return false;
  }
  into.clear();
  for (unsigned i = 0; i < formats.size(); ++i) {
    into.push_back({std::string(formats[i].cStr(), formats[i].size()), sizes[i]});
  }
  if (generation) {
    *generation = results.getGeneration();
  }
  co_return true;
}

base::Async<bool> Window::drag(std::vector<ClipboardItem> items, uint8_t actions, DragIcon size,
                               Window *icon) {
  co_return co_await drag(std::move(items), {}, actions, size, icon);
}
base::Async<bool> Window::drag(std::vector<ClipboardItem> items, std::vector<DragFile> files,
                               uint8_t actions, DragIcon size, Window *icon, bool carries) {
  size_t bytes = 0;
  for (const auto &item : items) {
    bytes += item.data.size();
  }
  for (const auto &file : files) {
    bytes += file.path.size();
  }
  auto drawn = size.width && size.height;
  if (!valid() || bytes > kMaximumClipboardBytes || items.size() > kMaximumClipboardFormats ||
      files.size() > kMaximumDragFiles || (drawn && (!icon || icon->state_ || icon->acquiring_))) {
    co_return false;
  }
  auto request = state_->window.dragRequest();
  base::Pageset pages;
  if (!fillClipboardItems(request.initItems(static_cast<unsigned>(items.size())), items, pages)) {
    co_return false;
  }
  if (pages.valid()) {
    request.handles.pages = std::move(pages);
  }
  auto given = request.initFiles(static_cast<unsigned>(files.size()));
  for (unsigned i = 0; i < files.size(); ++i) {
    given[i].setPath(capnp::Text::Reader(files[i].path.data(), files[i].path.size()));
    given[i].setWrite(files[i].write);
  }
  request.setActions(actions);
  request.setIconWidth(drawn ? size.width : 0);
  request.setIconHeight(drawn ? size.height : 0);
  request.setHotspotX(size.hotspotX);
  request.setHotspotY(size.hotspotY);
  request.setCarries(carries);
  auto answer = co_await request.send();
  if (!answer.ok() || !valid()) {
    co_return false;
  }
  if (drawn) {
    // The drag has started whether or not its icon opens here; without it, the cursor shows it.
    (void)co_await icon->attach(answer.handles.icon.take());
  }
  co_return true;
}
base::Async<bool> Window::acceptDrag(uint8_t action) {
  if (!valid()) {
    co_return false;
  }
  auto request = state_->window.acceptDragRequest();
  request.setAction(action);
  auto answer = co_await request.send();
  co_return answer.ok() && valid();
}
base::Async<bool> Window::dropped(std::vector<ClipboardItem> &into) {
  if (!valid()) {
    co_return false;
  }
  auto answer = co_await state_->window.droppedRequest().send();
  if (!answer.ok() || !valid()) {
    co_return false;
  }
  auto items = answer.results().getItems();
  if (items.size() > kMaximumClipboardFormats) {
    co_return false;
  }
  base::Pageset pages = answer.handles.pages.take();
  std::vector<ClipboardItem> read;
  for (auto item : items) {
    ClipboardItem taken{std::string(item.getFormat().cStr(), item.getFormat().size()), {}};
    if (pages.valid()) {
      if ((item.getSize() > kMaximumClipboardBytes) ||
          !readClipboardPages(pages, item.getOffset(), item.getSize(), taken.data)) {
        co_return false;
      }
    } else {
      auto data = item.getData();
      taken.data.assign(reinterpret_cast<const char *>(data.begin()), data.size());
    }
    read.push_back(std::move(taken));
  }
  into = std::move(read);
  co_return true;
}
base::Async<bool> Window::cancelDrag() {
  if (!valid()) {
    co_return false;
  }
  auto answer = co_await state_->window.cancelDragRequest().send();
  co_return answer.ok() && valid();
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
  case ::InputKind::RESET:
    return Input::kReset;
  case ::InputKind::UNFOCUSED:
    return Input::kUnfocused;
  case ::InputKind::CLOSE:
    return Input::kClose;
  case ::InputKind::RELATIVE_MOTION:
    return Input::kRelativeMotion;
  case ::InputKind::CAPTURE_CHANGED:
    return Input::kCaptureChanged;
  case ::InputKind::KEYBOARD_CAPTURE_CHANGED:
    return Input::kKeyboardCaptureChanged;
  case ::InputKind::COPY:
    return Input::kCopy;
  case ::InputKind::CUT:
    return Input::kCut;
  case ::InputKind::PASTE:
    return Input::kPaste;
  case ::InputKind::LAUNCHER:
    return Input::kLauncher;
  case ::InputKind::MENU:
    return Input::kMenu;
  case ::InputKind::SETTINGS:
    return Input::kSettings;
  case ::InputKind::PLUMB:
    return Input::kPlumb;
  case ::InputKind::SHOWN:
    return Input::kShown;
  case ::InputKind::HIDDEN:
    return Input::kHidden;
  case ::InputKind::SELECT_ALL:
    return Input::kSelectAll;
  case ::InputKind::DRAG_ENTER:
    return Input::kDragEnter;
  case ::InputKind::DRAG_MOTION:
    return Input::kDragMotion;
  case ::InputKind::DRAG_LEAVE:
    return Input::kDragLeave;
  case ::InputKind::DROP:
    return Input::kDrop;
  case ::InputKind::DRAG_ENDED:
    return Input::kDragEnded;
  case ::InputKind::COMMAND:
    return Input::kCommand;
  case ::InputKind::GUIDE:
    return Input::kGuide;
  case ::InputKind::GUIDE_END:
    return Input::kGuideEnd;
  case ::InputKind::HINTS:
    return Input::kHints;
  case ::InputKind::CLIPBOARD_CHANGED:
    return Input::kClipboardChanged;
  case ::InputKind::CLIPBOARD:
    return Input::kClipboard;
  case ::InputKind::SCREENSHOT_SCREEN:
    return Input::kScreenshotScreen;
  case ::InputKind::SCREENSHOT_WINDOW:
    return Input::kScreenshotWindow;
  case ::InputKind::SCREENSHOT_SELECTION:
    return Input::kScreenshotSelection;
  case ::InputKind::CHORD:
    return Input::kChord;
  case ::InputKind::STATUS_SEEN:
    return Input::kStatusSeen;
  case ::InputKind::STATUS_CHOSEN:
    return Input::kStatusChosen;
  case ::InputKind::STATUS_ACTION:
    return Input::kStatusAction;
  case ::InputKind::STATUS:
    return Input::kStatus;
  case ::InputKind::TEXT:
    return Input::kText;
  case ::InputKind::EMOJI:
    return Input::kEmoji;
  }

  return Input::kMotion;
}
} // namespace

base::Async<bool> Window::input(std::vector<Event> &into) {
  into.clear();

  if (!valid()) {
    co_return false;
  }

  auto request = state_->window.inputRequest();
  request.setCount(64);

  auto received = co_await request.send();
  if (!received.ok() || !valid()) {
    if (valid()) {
      base::logWarning("Reading this window's input failed with %ld.",
                       static_cast<long>(received.status()));
    }
    co_return false;
  }

  for (auto event : received.results().getEvents()) {
    Event carried;
    carried.kind = kindOf(event.getKind());
    carried.x = event.getX();
    carried.y = event.getY();
    carried.pastX = event.getPastX();
    carried.pastY = event.getPastY();
    carried.key = static_cast<uint16_t>(event.getKey());
    carried.keyAction = static_cast<uint8_t>(event.getKeyAction());
    carried.button = static_cast<uint16_t>(event.getButton());
    carried.buttonAction = static_cast<uint8_t>(event.getButtonAction());
    carried.scrollVertical = event.getScrollVertical();
    carried.scrollHorizontal = event.getScrollHorizontal();
    carried.scrollPhase = static_cast<ScrollPhase>(event.getScrollPhase());
    carried.dx = event.getDx();
    carried.dy = event.getDy();
    carried.captured = event.getCaptured();
    carried.dismissedPopup = event.getDismissedPopup();
    carried.stopping = event.getStopping();
    carried.text = event.getText().cStr();
    carried.shift = event.getShift();
    carried.time = event.getTime();
    carried.dragActions = event.getDragActions();
    carried.dragAction = event.getDragAction();
    carried.placement = event.getPlacement();
    for (auto format : event.getFormats()) {
      carried.formats.emplace_back(format.cStr(), format.size());
    }
    carried.command.assign(event.getCommand().cStr(), event.getCommand().size());
    input_ = std::max(input_, carried.time);
    into.push_back(carried);
  }

  co_return true;
}

base::Async<CommitResult> Window::commit(Frame frame, const Rectangle *damage, size_t count) {
  if (!valid() || !frame.valid() || count > UINT32_MAX || (count && !damage)) {
    co_return CommitResult::kFailed;
  }
  auto buffer = frame.storage_;
  bool owned = false;
  for (const auto &candidate : buffers_) {
    owned |= candidate == buffer;
  }
  if (!owned) {
    co_return CommitResult::kFailed;
  }
  const auto configuration = frame.configuration();
  if (configuration.generation != configuration_.generation) {
    co_return CommitResult::kReconfigured;
  }
  (void)buffer->ownership.submit();
  // Drawn: the round trip is an await, which lends the class to whatever runs meanwhile.
  stopDrawing(buffer->drawer);
  auto request = state_->window.commitRequest();
  request.setBuffer(buffer->identifier);
  request.setScale(configuration.scale);
  request.setGeneration(configuration.generation);
  request.setInput(input_);
  request.setOpaqueAround(opaqueAround_);
  auto rectangles = request.initDamage(static_cast<unsigned>(count));
  for (unsigned index = 0; index < rectangles.size(); ++index) {
    rectangles[index].setX(damage[index].x);
    rectangles[index].setY(damage[index].y);
    rectangles[index].setWidth(damage[index].width);
    rectangles[index].setHeight(damage[index].height);
  }
  auto shown = co_await request.send();
  if (!shown.ok()) {
    // A lost reply does not establish ownership. Stop using this connection unless the compositor
    // explicitly rejected the frame before accepting it.
    if (shown.status() == desktop::SystemCallError::kInvalid) {
      buffer->ownership.reject();
      if (co_await configure(0) && configuration.generation != configuration_.generation) {
        co_return CommitResult::kReconfigured;
      }
    }
    stop();
    co_return CommitResult::kFailed;
  }
  buffer->ownership.present(++commits_, configuration.generation);
  deadline_ = shown.results().getDeadline();
  shown_ = shown.results().getShown();
  std::vector<uint32_t> identifiers;
  for (auto identifier : shown.results().getReleased()) {
    identifiers.push_back(identifier);
  }
  noteReleased(identifiers);
  co_return CommitResult::kPresented;
}

base::Async<CommitResult> Window::commit(uint32_t attached, const Rectangle *damage, size_t count) {
  if (!valid() || count > UINT32_MAX || (count && !damage)) {
    co_return CommitResult::kFailed;
  }
  const auto configuration = configuration_;
  auto request = state_->window.commitRequest();
  request.setBuffer(attached);
  request.setScale(configuration.scale);
  request.setGeneration(configuration.generation);
  request.setInput(input_);
  request.setOpaqueAround(opaqueAround_);
  auto rectangles = request.initDamage(static_cast<unsigned>(count));
  for (unsigned index = 0; index < rectangles.size(); ++index) {
    rectangles[index].setX(damage[index].x);
    rectangles[index].setY(damage[index].y);
    rectangles[index].setWidth(damage[index].width);
    rectangles[index].setHeight(damage[index].height);
  }
  auto shown = co_await request.send();
  if (!shown.ok()) {
    // Refused before it was accepted, as for a configuration since changed, the buffer showing is
    // still the one before. Anything else leaves it unknown which buffers the compositor holds.
    if (shown.status() == desktop::SystemCallError::kInvalid) {
      if (co_await configure(0) && configuration.generation != configuration_.generation) {
        co_return CommitResult::kReconfigured;
      }
      co_return CommitResult::kFailed;
    }
    stop();
    co_return CommitResult::kFailed;
  }
  // An attached buffer's image is one of the window's, which acquired frames' ages count back
  // through.
  ++commits_;
  deadline_ = shown.results().getDeadline();
  shown_ = shown.results().getShown();
  std::vector<uint32_t> identifiers;
  for (auto identifier : shown.results().getReleased()) {
    identifiers.push_back(identifier);
  }
  noteReleased(identifiers);
  co_return CommitResult::kPresented;
}

std::vector<uint32_t> Window::released() {
  return state_ ? std::exchange(state_->released, {}) : std::vector<uint32_t>{};
}

void Window::noteReleased(std::span<const uint32_t> identifiers) {
  for (auto identifier : identifiers) {
    auto acquired = false;
    for (auto &candidate : buffers_) {
      if (candidate->identifier == identifier) {
        candidate->ownership.release();
        acquired = true;
      }
    }
    if (!acquired && state_) {
      state_->released.push_back(identifier);
    }
  }
}
} // namespace desktop::window
