/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The outputs of a Mac's displays
 *   Desktop Drivers
 **********************************************************/
#include "screen.h"

#include "light.h"

#include <algorithm>
#include <base/log.h>
#include <cstring>
#include <exception>
#include <utility>

namespace desktop::apple_dcp {
namespace {
constexpr size_t kPageSize = 4096;
constexpr uint32_t kPixelSize = 4;

// What a row of a picture is a multiple of.
constexpr uint32_t kRowAlignment = 64;

constexpr uint32_t strideOf(uint32_t width) {
  return (width * kPixelSize + kRowAlignment - 1) & ~(kRowAlignment - 1);
}
} // namespace

Screen::Screen(base::Executor &executor, Engine &engine, base::Device device, Connector connector)
    : executor_(executor), engine_(engine), device_(std::move(device)),
      connector_(std::move(connector)),
      channels_([this](const base::rpc::Server &caller) { forget(caller); }), turn_(executor) {
  auto size =
      (size_t{strideOf(connector_.width)} * connector_.height + kPageSize - 1) & ~(kPageSize - 1);
  frame_ = base::PagesetRef::create(size);
  frame_.alloc(0, size);
  frameMapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
  pixels_ = reinterpret_cast<const uint8_t *>(
      frameMapping_.map(frame_, size, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
                        frameMapping_.start()));
  if (connector_.builtIn) {
    level_ = engine.nits() ? levelOf(*engine.nits()) : UINT16_MAX;
  }
}

void Screen::connect(const std::vector<Mode> &modes, std::vector<uint8_t> edid) {
  modes_.clear();
  for (const auto &mode : modes) {
    auto same = [&](const Mode &each) {
      return (each.width == mode.width) && (each.height == mode.height) &&
             (each.refreshMillihertz == mode.refreshMillihertz);
    };
    if ((mode.width <= connector_.width) && (mode.height <= connector_.height) &&
        std::none_of(modes_.begin(), modes_.end(), same)) {
      modes_.push_back(mode);
    }
  }
  if (!connector_.builtIn) {
    std::stable_partition(modes_.begin(), modes_.end(),
                          [](const Mode &mode) { return mode.preferred; });
  }
  edid_ = std::move(edid);
}

void Screen::disconnect() {
  modes_.clear();
  edid_.clear();
}

std::optional<Mode> Screen::find(uint32_t width, uint32_t height, uint32_t refresh,
                                 uint32_t minimumRefresh) const {
  auto found = std::find_if(modes_.begin(), modes_.end(), [&](const Mode &mode) {
    return (mode.width == width) && (mode.height == height) &&
           (!refresh || (mode.refreshMillihertz == refresh)) &&
           (!minimumRefresh || (mode.minimumRefreshMillihertz == minimumRefresh));
  });
  if (found == modes_.end()) {
    return std::nullopt;
  }
  auto mode = *found;
  mode.minimumRefreshMillihertz = minimumRefresh;
  return mode;
}

// Says what the mode is now to those who wait to hear.
void Screen::become(std::optional<Mode> mode) {
  lit_ = std::move(mode);
  stride_ = lit_ ? strideOf(lit_->width) : 0;
  ++generation_;
  auto waiting = std::move(watchers_);
  watchers_.clear();
  for (auto &context : waiting) {
    answer(context);
  }
}

// Has both pictures be large enough for the mode, and all of both behind the frame.
bool Screen::makeRoom() {
  auto size = size_t{stride_} * lit_->height;
  for (auto &picture : pictures_) {
    if (picture.memory.size < size) {
      try {
        auto larger = allocate(device_, size);
        outgrown_.push_back(std::exchange(picture.memory, std::move(larger)));
      } catch (const std::exception &) {
        base::logError("There is no memory for a picture of %ux%u.", lit_->width, lit_->height);
        return false;
      }
    }
    picture.stale = {{0, 0, lit_->width, lit_->height}};
  }
  return true;
}

void Screen::alreadyOn(const Mode &mode) {
  become(mode);
  (void)makeRoom();
}

base::Async<bool> Screen::light(const Mode &mode) {
  auto turn = co_await turn_.lock();
  if (lit_ && !blanked_ && !co_await engine_.turnOff()) {
    co_return false;
  }
  blanked_ = false;
  lightDue_ = true;
  auto done = co_await engine_.turnOn(mode);
  if (done) {
    become(mode);
    done = makeRoom() && co_await present();
    showing_.framebufferShown();
  }
  if (!done) {
    (void)co_await engine_.turnOff();
    become(std::nullopt);
  }
  co_return done;
}

base::Async<bool> Screen::putOut() {
  auto turn = co_await turn_.lock();
  if (!lit_) {
    co_return true;
  }
  auto done = blanked_ || co_await engine_.turnOff();
  blanked_ = false;
  retire();
  become(std::nullopt);
  co_return done;
}

template <typename Context> void Screen::answer(Context &context) {
  context.results().setWidth(lit_ ? lit_->width : 0);
  context.results().setHeight(lit_ ? lit_->height : 0);
  context.results().setStride(stride_);
  context.results().setGeneration(generation_);
  context.reply();
}

base::rpc::Handled Screen::mode(ModeContext context) {
  answer(context);
  co_return;
}

base::rpc::Handled Screen::frame(FrameContext context) {
  context.handles.pages =
      frame_.duplicate(PagesetRights::kTransfer | PagesetRights::kRead | PagesetRights::kWrite |
                       PagesetRights::kDuplicate | PagesetRights::kObserve);
  context.reply();
  co_return;
}

// Answered once the frame is on the screen, so a caller that draws the next one then draws one
// for each vertical update.
base::rpc::Handled Screen::flush(FlushContext context) {
  auto turn = co_await turn_.lock();
  std::vector<Rectangle> changed;
  for (auto each : context.params().getRectangles()) {
    auto rectangle = clip({each.getX(), each.getY(), each.getWidth(), each.getHeight()});
    if (rectangle.width && rectangle.height) {
      changed.push_back(rectangle);
    }
  }
  if (!changed.empty()) {
    for (auto &picture : pictures_) {
      picture.stale.insert(picture.stale.end(), changed.begin(), changed.end());
    }
    if (!blanked_ && !co_await present()) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    retire();
    showing_.flushed(context.replyTarget().server);
  }
  context.reply();
  co_return;
}

base::rpc::Handled Screen::watch(WatchContext context) {
  if (context.params().getSince() != generation_) {
    answer(context);
  } else {
    watchers_.push_back(std::move(context));
  }
  co_return;
}

// The display is turned off while it is blanked, rather than shown black.
base::rpc::Handled Screen::blank(BlankContext context) {
  auto blanked = context.params().getBlanked();
  auto turn = co_await turn_.lock();
  if (lit_ && (blanked != blanked_)) {
    auto done = false;
    if (blanked) {
      done = co_await engine_.turnOff();
    } else {
      lightDue_ = true;
      done = co_await engine_.turnOn(Mode(*lit_)) && co_await presentAgain();
    }
    if (!done) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    blanked_ = blanked;
  }
  context.reply();
  co_return;
}

base::rpc::Handled Screen::showing(ShowingContext context) {
  showing_.watch(std::move(context));
  co_return;
}

base::rpc::Handled Screen::brightness(BrightnessContext context) {
  if (!connector_.builtIn) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  context.results().setLevel(level_);
  context.results().setDimmest(static_cast<float>(kDimmest) / kBrightest);
  context.reply();
  co_return;
}

// With the next frame, if one is being shown, and otherwise without one.
base::rpc::Handled Screen::setBrightness(SetBrightnessContext context) {
  if (!connector_.builtIn) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  level_ = context.params().getLevel();
  lightDue_ = true;
  auto turn = co_await turn_.lock();
  if (lightDue_ && lit_ && !blanked_ && !co_await show(std::nullopt)) {
    context.fail(SystemCallError::kUnexpected);
    co_return;
  }
  context.reply();
  co_return;
}

base::rpc::Handled Screen::setCursor(SetCursorContext context) {
  context.fail(SystemCallError::kNoCall);
  co_return;
}

base::rpc::Handled Screen::moveCursor(MoveCursorContext context) {
  context.fail(SystemCallError::kNoCall);
  co_return;
}

base::rpc::Handled Screen::setColor(SetColorContext context) {
  context.fail(SystemCallError::kNoCall);
  co_return;
}

// `caller`'s channel has ended: drops the calls it left waiting.
void Screen::forget(const base::rpc::Server &caller) {
  std::erase_if(watchers_, [&caller](const WatchContext &context) {
    return context.replyTarget().server == &caller;
  });
  showing_.forget(&caller);
}

Rectangle Screen::clip(Rectangle rectangle) const {
  auto width = lit_ ? lit_->width : 0;
  auto height = lit_ ? lit_->height : 0;
  rectangle.x = std::min(rectangle.x, width);
  rectangle.y = std::min(rectangle.y, height);
  rectangle.width = std::min(rectangle.width, width - rectangle.x);
  rectangle.height = std::min(rectangle.height, height - rectangle.y);
  return rectangle;
}

// Brings the picture that is not on the screen up to the frame, and puts it there.
base::Async<bool> Screen::present() {
  auto &next = pictures_[front_ ? 0 : 1];
  for (const auto &rectangle : next.stale) {
    auto length = size_t{rectangle.width} * kPixelSize;
    for (uint32_t row = 0; row < rectangle.height; ++row) {
      auto at = size_t{rectangle.y + row} * stride_ + size_t{rectangle.x} * kPixelSize;
      std::memcpy(next.memory.bytes + at, pixels_ + at, length);
    }
  }
  next.stale.clear();
  base::deviceFence();
  Engine::Picture picture{.address = next.memory.address,
                          .width = lit_->width,
                          .height = lit_->height,
                          .stride = stride_};
  auto done = co_await show(picture);
  if (done) {
    front_ = !front_;
    shown(nullptr, picture);
  }
  co_return done;
}

// Puts back what was on the screen when it was turned off.
base::Async<bool> Screen::presentAgain() {
  co_return buffer_ ? co_await show(bufferPicture_) : co_await present();
}

// A picture is on the screen, of a buffer or of the frame, and the one before it is not.
void Screen::shown(std::shared_ptr<GpuBuffer> buffer, const Engine::Picture &picture) {
  if (buffer != buffer_) {
    retire();
  }
  buffer_ = std::move(buffer);
  bufferPicture_ = picture;

  // A display that was unplugged may still have the one before.
  if (engine_.connected()) {
    retired_.clear();
    for (auto &memory : outgrown_) {
      if (memory.pages.valid()) {
        device_.unmap(memory.pages.handle());
      }
    }
    outgrown_.clear();
  }
}

// The buffer is not what to show any more, though the display may have it until it shows another.
void Screen::retire() {
  if (buffer_ && (std::find(retired_.begin(), retired_.end(), buffer_) == retired_.end())) {
    retired_.push_back(buffer_);
  }
  buffer_.reset();
}

base::Async<SystemCallError> Screen::showBuffer(std::shared_ptr<GpuBuffer> buffer, Part part,
                                                const void *owner) {
  auto turn = co_await turn_.lock();
  if (!lit_ || blanked_) {
    co_return SystemCallError::kNotReady;
  }
  auto below = lit_->height - part.height;
  if ((part.width != lit_->width) || (below && (below != connector_.camera.height)) ||
      (part.stride < part.width * kPixelSize) || (part.stride % kRowAlignment) ||
      (part.offset % kRowAlignment) ||
      (part.offset + uint64_t{part.stride} * part.height > buffer->size())) {
    co_return SystemCallError::kInvalid;
  }
  auto address = buffer->reach(device_);
  if (!address) {
    co_return SystemCallError::kNoMemory;
  }
  Engine::Picture picture{.address = *address + part.offset,
                          .width = part.width,
                          .height = part.height,
                          .stride = part.stride,
                          .top = below,
                          .tenBits = part.tenBits};
  if (!co_await show(picture)) {
    co_return SystemCallError::kUnexpected;
  }
  shown(std::move(buffer), picture);
  showing_.imageShown(owner);
  co_return SystemCallError::kSuccess;
}

base::Async<bool> Screen::show(const std::optional<Engine::Picture> &picture) {
  std::optional<uint32_t> light;
  if (connector_.builtIn && (lightDue_ || engine_.wantsLight())) {
    light = lightFor(level_);
  }
  lightDue_ = false;
  co_return co_await engine_.show(picture, light);
}

void Displays::add(Screen &screen) {
  auto after = std::find_if(screens_.begin(), screens_.end(), [&](const Screen *each) {
    return each->connector().identifier > screen.connector().identifier;
  });
  screens_.insert(after, &screen);
  changed();
}

void Displays::serve(base::Channel channel) {
  std::erase_if(callers_, [this](const auto &caller) {
    if (!caller->finished()) {
      return false;
    }
    std::erase_if(waiting_, [&](const OutputsContext &context) {
      return context.replyTarget().server == &caller->transport();
    });
    return caller->idle();
  });
  auto caller = std::make_unique<rpc::Display::Server>(executor_, std::move(channel), *this);
  caller->start();
  callers_.push_back(std::move(caller));
}

void Displays::changed() {
  ++generation_;
  auto waiting = std::move(waiting_);
  waiting_.clear();
  for (auto &context : waiting) {
    describe(context);
  }
}

template <typename Context> void Displays::describe(Context &context) {
  context.results().setGeneration(generation_);
  auto outputs = context.results().initOutputs(static_cast<unsigned>(screens_.size()));
  for (size_t i = 0; i < screens_.size(); ++i) {
    const auto &screen = *screens_[i];
    auto output = outputs[static_cast<unsigned>(i)];
    output.setIdentifier(screen.connector().identifier);
    output.setConnector(screen.connector().name.c_str());
    output.setBuiltIn(screen.connector().builtIn);
    output.setConnected(screen.connected());
    if (!screen.edid().empty()) {
      output.setEdid(capnp::Data::Reader(screen.edid().data(), screen.edid().size()));
    }
    auto modes = output.initModes(static_cast<unsigned>(screen.modes().size()));
    for (size_t at = 0; at < screen.modes().size(); ++at) {
      const auto &mode = screen.modes()[at];
      display::setMode(modes[static_cast<unsigned>(at)], mode.width, mode.height,
                       mode.refreshMillihertz, false, mode.minimumRefreshMillihertz);
    }
    if (const auto &camera = screen.connector().camera; camera.height) {
      auto place = output.initCamera();
      place.setX(camera.x);
      place.setY(camera.y);
      place.setWidth(camera.width);
      place.setHeight(camera.height);
    }
    output.setLit(screen.lit().has_value());
    auto mode = screen.lit().value_or(Mode{});
    display::setMode(output.initMode(), mode.width, mode.height, mode.refreshMillihertz, false,
                     mode.minimumRefreshMillihertz);
  }
  context.reply();
}

base::rpc::Handled Displays::outputs(OutputsContext context) {
  if (context.params().getSince() != generation_) {
    describe(context);
  } else {
    waiting_.push_back(std::move(context));
  }
  co_return;
}

Screen *Displays::find(uint32_t identifier) const {
  auto found = std::find_if(screens_.begin(), screens_.end(), [&](const Screen *each) {
    return each->connector().identifier == identifier;
  });
  return (found != screens_.end()) ? *found : nullptr;
}

base::rpc::Handled Displays::output(OutputContext context) {
  auto *screen = find(context.params().getIdentifier());
  if (!screen) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  auto pair = base::Channel::create();
  screen->serve(std::move(pair.first));
  context.handles.output = std::move(pair.second);
  context.reply();
  co_return;
}

// Checked whole before anything changes. Each output has a display engine of its own, so any can be
// lit together.
base::rpc::Handled Displays::configure(ConfigureContext context) {
  struct Setting {
    Screen *screen = nullptr;
    std::optional<Mode> mode;
  };
  auto turn = co_await turn_.lock();
  std::vector<Setting> settings;
  for (auto asked : context.params().getOutputs()) {
    auto *screen = find(asked.getIdentifier());
    auto known = screen && std::none_of(settings.begin(), settings.end(),
                                        [&](const Setting &each) { return each.screen == screen; });
    Setting setting;
    if (known) {
      setting.screen = screen;
    }
    if (known && asked.getLit()) {
      auto mode = asked.getMode();
      setting.mode = screen->find(mode.getWidth(), mode.getHeight(), mode.getRefreshMillihertz(),
                                  mode.getMinimumRefreshMillihertz());
      known = setting.mode && !mode.getHdr() && !asked.hasTransform();
    }
    if (!known) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    settings.push_back(setting);
  }

  auto done = true;
  auto moved = false;
  for (const auto &setting : settings) {
    if (setting.mode != setting.screen->lit()) {
      moved = true;
      done = (setting.mode ? co_await setting.screen->light(*setting.mode)
                           : co_await setting.screen->putOut()) &&
             done;
    }
  }
  if (moved) {
    changed();
  }
  if (!done) {
    context.fail(SystemCallError::kUnexpected);
    co_return;
  }
  context.reply();
  co_return;
}

base::rpc::Handled Displays::accelerator(AcceleratorContext context) {
  auto pair = base::Channel::create();
  accelerator_.serve(std::move(pair.first));
  context.handles.gpu = std::move(pair.second);
  context.reply();
  co_return;
}
} // namespace desktop::apple_dcp
