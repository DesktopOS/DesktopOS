/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   An output the driver lights
 *   Desktop Drivers
 **********************************************************/
#include "output.h"

#include "../firmwarefb/pixels.h"
#include "memory.h"

#include <algorithm>
#include <base/log.h>
#include <cstring>
#include <utility>

namespace desktop::intel_gpu {
namespace {
constexpr size_t kPageSize = 0x1000;

// One of a transform's curves, or nothing for one the pipe does not hold: HDR's, which no output of
// this driver offers.
std::optional<color::Curve> curveOf(::ColorCurve::Reader curve) {
  color::Curve made;
  if (curve.isSrgb()) {
    made.kind = color::Curve::Kind::kSrgb;
  } else if (curve.isTable()) {
    made.kind = color::Curve::Kind::kTable;
    for (auto value : curve.getTable()) {
      made.table.push_back(value);
    }
  } else if (!curve.isIdentity()) {
    return std::nullopt;
  }
  return made;
}
} // namespace

std::optional<color::PipeColor> pipeColorOf(::ColorTransform::Reader transform) {
  std::vector<float> numbers;
  for (auto number : transform.getMatrix()) {
    numbers.push_back(number);
  }
  auto degamma = curveOf(transform.getDegamma());
  auto regamma = curveOf(transform.getRegamma());
  if (!degamma || !regamma) {
    return std::nullopt;
  }
  return color::pipeColor(*degamma, numbers, *regamma);
}

PipeOutput::PipeOutput(base::Executor &executor, Lighting &lighting, std::string name,
                       Presenting::Size most)
    : executor_(executor), lighting_(lighting), name_(std::move(name)), lock_(executor),
      cursorLock_(executor), landed_(executor) {
  frameSize_ = (size_t{most.width} * most.height * 4 + kPageSize - 1) & ~(kPageSize - 1);
  frame_ = base::PagesetRef::create(frameSize_);
  frame_.alloc(0, frameSize_);
  frameMapping_ = base::Vmar::reserve(kCurrentAddressSpace, frameSize_);
  pixels_ = reinterpret_cast<uint32_t *>(
      frameMapping_.map(frame_, frameSize_, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack,
                        0, frameMapping_.start()));
}

base::Async<bool> PipeOutput::start(const Canvas &canvas, bool keep) {
  auto held = co_await lock_.lock();
  const auto &plan = lighting_.plan();
  canvas_ = canvas;
  layout_ = {.width = plan.timing.width,
             .height = plan.timing.height,
             .stride = plan.stride,
             .bytesPerPixel = 4,
             .redMask = 0x00ff0000,
             .greenMask = 0x0000ff00,
             .blueMask = 0x000000ff,
             .reservedMask = 0xff000000};
  front_ = 0;
  pending_ = {};
  damageAll();
  if (keep) {
    pending_[front_].clear();
  }
  blanked_ = false;
  showing_.framebufferShown();
  modeChanged();
  co_return co_await light("");
}

base::Async<bool> PipeOutput::putOut() {
  auto held = co_await lock_.lock();
  co_await settle();
  if (std::exchange(lit_, false)) {
    co_await lighting_.darken();
  }
  // A picture being copied for the cursor has to be done with the canvas.
  auto cursor = co_await cursorLock_.lock();
  letWaitingGo();
  shown_.reset();
  showing_.framebufferShown();
  canvas_ = {};
  layout_ = {};
  pending_ = {};
  blanked_ = false;
  suspended_ = false;
  cursorImage_ = false;
  cursorVisible_ = false;
  modeChanged();
  co_return true;
}

base::Async<bool> PipeOutput::relight() {
  auto held = co_await lock_.lock();
  co_await settle();
  if (!shows()) {
    co_return true;
  }
  lit_ = false;
  co_await lighting_.darken();
  co_return co_await light(" after its link failed");
}

base::Async<bool> PipeOutput::setVariable(bool variable) {
  if (variable && !lighting_.plan().variable) {
    co_return false;
  }
  auto held = co_await lock_.lock();
  variable_ = variable;
  if (shows()) {
    lighting_.setVariable(variable);
  }
  base::logInfo("%s's refresh is %s.", name_.c_str(), variable ? "variable" : "fixed");
  co_return true;
}

base::Async<bool> PipeOutput::convert(color::PipeColor color, bool withPicture) {
  auto held = co_await lock_.lock();
  if (withPicture || heldColor_) {
    heldColor_ = std::move(color);
  } else {
    lighting_.pipe().setColor(std::move(color), shows());
  }
  co_return true;
}

std::optional<Pipe::Change> PipeOutput::takeHeld() {
  if (!heldColor_) {
    return std::nullopt;
  }
  Pipe::Change change{std::move(*heldColor_), cursor()};
  heldColor_.reset();
  cursorHeld_ = false;
  return change;
}

base::Async<bool> PipeOutput::suspend() {
  auto held = co_await lock_.lock();
  co_await settle();
  suspended_ = true;
  if (std::exchange(lit_, false)) {
    co_await lighting_.darken();
  }
  co_return true;
}

base::Async<bool> PipeOutput::resume() {
  auto held = co_await lock_.lock();
  suspended_ = false;
  // A buffer presented while asleep is what the display shows from now on: it lands once the
  // display lights with it, or at once where it stays dark.
  std::function<void()> landed;
  if (waiting_) {
    if (auto change = takeHeld()) {
      lighting_.pipe().setColor(std::move(change->color), false);
    }
    shown_ = std::move(waiting_->image);
    landed = std::move(waiting_->done);
    waiting_.reset();
    showing_.imageShown(shown_->owner);
  }
  damageAll();
  auto lights = !on() || blanked_ || lit_ || co_await light(" after the machine woke");
  if (landed) {
    landed();
  }
  co_return lights;
}

base::rpc::Handled PipeOutput::mode(ModeContext context) {
  answer(context);
  co_return;
}

base::rpc::Handled PipeOutput::frame(FrameContext context) {
  context.handles.pages =
      frame_.duplicate(PagesetRights::kTransfer | PagesetRights::kRead | PagesetRights::kWrite |
                       PagesetRights::kDuplicate | PagesetRights::kObserve);
  context.reply();
  co_return;
}

// The rectangles copied into the surface not on the screen, with those the last flush copied into
// the other, then that surface shown from the next vertical blank. Answered once it is scanned
// out, so a caller drawing a frame per flush draws one per refresh. A client's buffer shown until
// then is let go of.
base::rpc::Handled PipeOutput::flush(FlushContext context) {
  auto rectangles = context.params().getRectangles();
  auto *server = context.replyTarget().server;
  if (rectangles.size()) {
    auto held = co_await lock_.lock();
    co_await settle();
    if (on()) {
      for (auto rectangle : rectangles) {
        damage({rectangle.getX(), rectangle.getY(), rectangle.getWidth(), rectangle.getHeight()});
      }
      if (shows()) {
        auto back = (front_ + 1) % surfaces();
        copyPending(back);
        co_await flipTo(back, takeHeld());
        front_ = back;
      }
      shown_.reset();
      letWaitingGo();
    }
  }
  showing_.flushed(server);
  context.reply();
  co_return;
}

base::rpc::Handled PipeOutput::showing(ShowingContext context) {
  showing_.watch(std::move(context));
  co_return;
}

// Blanking darkens the display: backlight, pipe, link and panel power off, as Linux's DPMS off
// does, with DC6 allowed once no output is lit. Unblanking lights it again with the whole frame,
// which for the panel takes its power cycle and power-up delays, about 0.7 seconds on the XPS 13.
base::rpc::Handled PipeOutput::blank(BlankContext context) {
  auto blanked = context.params().getBlanked();
  auto held = co_await lock_.lock();
  co_await settle();
  if (on() && (blanked != blanked_)) {
    blanked_ = blanked;
    // While the machine is suspended, waking decides: the display lights then only if it is not
    // blanked.
    if (blanked && std::exchange(lit_, false)) {
      co_await lighting_.darken();
    } else if (!blanked && !suspended_) {
      damageAll();
      co_await light(" after blanking");
    }
  }
  context.reply();
  co_return;
}

base::rpc::Handled PipeOutput::watch(WatchContext context) {
  if (context.params().getSince() != generation_) {
    answer(context);
  } else {
    watchers_.push_back(std::move(context));
  }
  co_return;
}

base::rpc::Handled PipeOutput::brightness(BrightnessContext context) {
  auto level = lighting_.brightness();
  if (!level) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  context.results().setLevel(*level);
  context.results().setDimmest(lighting_.dimmest());
  context.reply();
  co_return;
}

// Shown at once while lit; otherwise kept for the next lighting.
base::rpc::Handled PipeOutput::setBrightness(SetBrightnessContext context) {
  if (!lighting_.brightness()) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  lighting_.setBrightness(context.params().getLevel(), shows());
  context.reply();
  co_return;
}

// The cursor is on the pipe's cursor plane where there is memory for its pictures, and otherwise
// the compositor's to draw.
base::rpc::Handled PipeOutput::setCursor(SetCursorContext context) {
  auto parameters = context.params();
  auto width = parameters.getWidth();
  auto height = parameters.getHeight();
  auto hotspotX = parameters.getHotspotX();
  auto hotspotY = parameters.getHotspotY();
  auto pixels = parameters.getPixels();
  auto held = co_await cursorLock_.lock();
  if (!canvas_.cursors[0]) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  if (!width || !height || (width > reg::kCursorSide) || (height > reg::kCursorSide) ||
      (pixels.size() != size_t{width} * height * 4) || (hotspotX >= width) ||
      (hotspotY >= height)) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }

  // Into the picture the cursor is not scanning out: the other one, once the last change has
  // landed, so the change does not tear. One held for the next picture is not scanned out yet.
  auto &pipe = lighting_.pipe();
  const auto &addresses = lighting_.plan().cursors;
  auto next = cursorHeld_ ? cursorSlot_ : 1 - cursorSlot_;
  if (pipe.cursorOn() && pipe.cursorShows(addresses[next])) {
    (void)co_await pipe.cursorLanded(addresses[cursorSlot_], kFlipLimit);
  }
  auto *to = const_cast<uint8_t *>(canvas_.cursors[next]);
  constexpr auto kRow = size_t{reg::kCursorSide} * 4;
  for (uint32_t row = 0; row < reg::kCursorSide; ++row) {
    auto *line = to + row * kRow;
    auto copied = row < height ? size_t{width} * 4 : 0;
    if (copied) {
      std::memcpy(line, pixels.begin() + size_t{row} * width * 4, copied);
    }
    std::memset(line + copied, 0, kRow - copied);
  }
  if (canvas_.cached) {
    writeBack(to, reg::kCursorBytes);
  }
  firmwarefb::completeWrites();
  cursorSlot_ = next;
  cursorHeld_ = heldColor_.has_value();
  cursorImage_ = true;
  hotspotX_ = hotspotX;
  hotspotY_ = hotspotY;
  placeCursor();
  context.reply();
}

base::rpc::Handled PipeOutput::moveCursor(MoveCursorContext context) {
  if (!canvas_.cursors[0]) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  auto parameters = context.params();
  cursorX_ = parameters.getX();
  cursorY_ = parameters.getY();
  cursorVisible_ = parameters.getVisible();
  placeCursor();
  context.reply();
}

// The pipe's color blocks convert the picture and the cursor: from the next frame while lit, or the
// next picture's, and at every lighting after. kInvalid for a transform they cannot hold
// (color::pipeColor).
base::rpc::Handled PipeOutput::setColor(SetColorContext context) {
  auto color = pipeColorOf(context.params().getTransform());
  if (!color) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  co_await convert(std::move(*color), context.params().getWithPicture());
  context.reply();
}

void PipeOutput::forget(const base::rpc::Server &caller) {
  std::erase_if(watchers_, [&caller](const WatchContext &context) {
    return context.replyTarget().server == &caller;
  });
  showing_.forget(&caller);
}

// Written now, and landed once the watcher sees the plane scan it out, which is when the image it
// replaces is let go of. Kept through blanking and suspending, and shown again by the next
// lighting.
//
// While the machine suspends to idle, a present waits for waking, which lights the display with it,
// as a suspended driver holds requests rather than failing them: its caller, a compositor finishing
// a pass it began as the machine went to sleep, does not know the display is dark, and would take a
// refusal as a present that failed. A later one takes its place, and it lands unshown. While
// blanked the caller knows, and is refused.
base::Async<SystemCallError> PipeOutput::present(Image image, std::function<void()> done) {
  auto held = co_await lock_.lock();
  co_await settle();
  if (!on() || blanked_ || (image.size != size()) || (!lit_ && !suspended_)) {
    co_return SystemCallError::kNotReady;
  }
  if (suspended_) {
    letWaitingGo();
    waiting_.emplace(InFlight{std::move(image), std::move(done)});
    co_return SystemCallError::kSuccess;
  }
  auto address = image.surface.address;
  co_await lighting_.pipe().flip(lighting_.plan(), image.surface, takeHeld());
  inFlight_.emplace(InFlight{std::move(image), std::move(done)});
  executor_.spawn(watchFlip(address));
  co_return SystemCallError::kSuccess;
}

base::Async<bool> PipeOutput::release(const void *owner) {
  auto held = co_await lock_.lock();
  co_await settle();
  if (waiting_ && (waiting_->image.owner == owner)) {
    letWaitingGo();
  }
  if (!shown_ || (shown_->owner != owner)) {
    co_return true;
  }
  if (shows()) {
    copyPending(front_);
    co_await flipTo(front_);
  }
  shown_.reset();
  showing_.framebufferShown();
  co_return true;
}

Surface PipeOutput::own(unsigned index) const {
  const auto &plan = lighting_.plan();
  return {
      .address = plan.surfaces[index], .stride = plan.stride, .format = reg::kPlaneFormatXrgb8888};
}

Surface PipeOutput::shownSurface() {
  if (shown_) {
    return shown_->surface;
  }
  copyPending(front_);
  return own(front_);
}

base::Async<bool> PipeOutput::light(const char *when) {
  lit_ = co_await lighting_.light(shownSurface(), variable_);
  if (!lit_) {
    base::logError("%s did not light%s.", name_.c_str(), when);
  }
  placeCursor();
  co_return lit_;
}

void PipeOutput::letWaitingGo() {
  if (waiting_) {
    auto replaced = std::move(*waiting_);
    waiting_.reset();
    replaced.done();
  }
}

base::Async<bool> PipeOutput::settle() {
  while (inFlight_) {
    co_await landed_;
  }
  co_return true;
}

base::Async<bool> PipeOutput::flipTo(unsigned index, std::optional<Pipe::Change> change) {
  auto &pipe = lighting_.pipe();
  // Copied into while it is on the screen: the frame after shows it.
  if (!shown_ && (index == front_)) {
    if (change) {
      pipe.setColor(std::move(change->color), true);
      placeCursor();
    }
    co_await pipe.waitFrame();
    co_return true;
  }
  auto surface = own(index);
  co_await pipe.flip(lighting_.plan(), surface, std::move(change));
  if (!co_await pipe.landed(surface.address, kFlipLimit)) {
    late();
  }
  co_return true;
}

// The cursor as last set and moved, on the screen while the display is lit: lighting leaves it off.
// Its picture's hot spot is at the position moveCursor gave. Held while a color is, for the picture
// both go with. Not called while the display darkens, which lit_ already says it is.
void PipeOutput::placeCursor() {
  auto placed = cursor();
  if (!placed || !shows() || heldColor_) {
    return;
  }
  lighting_.pipe().placeCursor(lighting_.plan(), *placed);
  if (placed->shown && !std::exchange(cursorAnnounced_, true)) {
    base::logInfo("%s's cursor plane shows the cursor.", name_.c_str());
  }
}

std::optional<Pipe::Cursor> PipeOutput::cursor() const {
  if (!canvas_.cursors[0]) {
    return std::nullopt;
  }
  return Pipe::Cursor{.address = lighting_.plan().cursors[cursorSlot_],
                      .x = cursorX_ - static_cast<int32_t>(hotspotX_),
                      .y = cursorY_ - static_cast<int32_t>(hotspotY_),
                      .shown = cursorImage_ && cursorVisible_};
}

void PipeOutput::late() {
  ++lateFlips_;
  if ((lateFlips_ == 1) || !(lateFlips_ % 1000)) {
    base::logError("A flip of %s was not scanned out within %lld ms (%u so far).", name_.c_str(),
                   static_cast<long long>(kFlipLimit.count()), lateFlips_);
  }
}

// A client's buffer has been scanned out, or the wait for it gave up: it is what the display shows,
// and the one before it may go.
base::Task PipeOutput::watchFlip(uint32_t address) {
  if (!co_await lighting_.pipe().landed(address, kFlipLimit)) {
    late();
  }
  auto flip = std::move(*inFlight_);
  inFlight_.reset();
  shown_ = std::move(flip.image);
  showing_.imageShown(shown_->owner);
  flip.done();
  landed_.notify();
}

template <typename Context> void PipeOutput::answer(Context &context) const {
  context.results().setWidth(layout_.width);
  context.results().setHeight(layout_.height);
  context.results().setStride(layout_.width * 4);
  context.results().setGeneration(generation_);
  context.reply();
}

void PipeOutput::modeChanged() {
  ++generation_;
  for (auto &context : std::exchange(watchers_, {})) {
    answer(context);
  }
}

void PipeOutput::damage(const Damage &rectangle) {
  for (unsigned surface = 0; surface < surfaces(); ++surface) {
    auto &pending = pending_[surface];
    if (pending.size() >= kMostPending) {
      pending.assign(1, Damage{0, 0, layout_.width, layout_.height});
    } else {
      pending.push_back(rectangle);
    }
  }
}

void PipeOutput::copyPending(unsigned surface) {
  auto *to = canvas_.surfaces[surface];
  for (const auto &rectangle : pending_[surface]) {
    firmwarefb::copy(layout_, to, pixels_, rectangle.x, rectangle.y, rectangle.width,
                     rectangle.height);
    if (canvas_.cached && (rectangle.y < layout_.height)) {
      auto rows = std::min(rectangle.height, layout_.height - rectangle.y);
      writeBack(const_cast<const uint8_t *>(to) + size_t{rectangle.y} * layout_.stride,
                size_t{rows} * layout_.stride);
    }
  }
  pending_[surface].clear();
  firmwarefb::completeWrites();
}
} // namespace desktop::intel_gpu
