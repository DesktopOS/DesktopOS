/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Windows onto a block device
 *   Desktop Block Driver Library
 **********************************************************/
#pragma once
#include <atomic>
#include <base/channel.h>
#include <base/system/systemcall.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

// The blocks a Block connection reaches: all of its device's, or a window that another connection
// opened on them (Block.openWindow), which is how the Volumes service gives a partition's holder a
// connection straight to the driver rather than forwarding each of its transfers. See
// drivers/block.capnp and services/storage.md#block-cache-and-removable-media.
namespace desktop::block {

class Window {
public:
  // The whole device.
  Window() = default;

  // The whole of a device nothing may be written to.
  static Window readOnlyDevice() {
    Window whole;
    whole.readOnly_ = true;
    return whole;
  }

  // `count` blocks from `first` of the device, read-only if `readOnly`.
  Window(uint64_t first, uint64_t count, bool readOnly)
      : first_(first), count_(count), readOnly_(readOnly),
        closed_(std::make_shared<std::atomic<bool>>(false)) {}

  // A window onto `count` blocks from `first` of this one, in this one's numbering: read-only if
  // `readOnly` or this one is, and closed whenever this one is, as well as when closed itself. The
  // caller has checked the range with checkWindow.
  Window within(uint64_t first, uint64_t count, bool readOnly) const {
    Window inner(first_ + first, count, readOnly || readOnly_);
    inner.outer_ = outer_;
    if (closed_) {
      inner.outer_.push_back(closed_);
    }
    return inner;
  }

  // Whether this is a window rather than the whole device. A window opens windows only within
  // itself, so one given a window cannot widen it.
  bool windowed() const { return count_ != 0; }

  // How many blocks it reaches, of a device of `deviceBlocks`.
  uint64_t blocks(uint64_t deviceBlocks) const { return windowed() ? count_ : deviceBlocks; }

  bool readOnly() const { return readOnly_; }

  // Where a request for `count` blocks at `block`, in this connection's numbering, starts on a
  // device of `deviceBlocks`, in `at`. kCanceled once the window is closed, kOutOfBounds for a
  // range past its end, and kAccessDenied for a write to a read-only one.
  SystemCallError place(uint64_t block, uint64_t count, uint64_t deviceBlocks, bool writing,
                        uint64_t &at) const {
    if (closed()) {
      return SystemCallError::kCanceled;
    }
    auto reach = blocks(deviceBlocks);
    if ((block >= reach) || (count > reach - block)) {
      return SystemCallError::kOutOfBounds;
    }
    if (writing && readOnly_) {
      return SystemCallError::kAccessDenied;
    }
    at = first_ + block;
    return SystemCallError::kSuccess;
  }

  // kCanceled once closed, for the calls that name no blocks.
  SystemCallError usable() const {
    return closed() ? SystemCallError::kCanceled : SystemCallError::kSuccess;
  }

  // What the connection that opened it closes it through. A device's queues can run on threads of
  // their own, so the opener and the window may be served on different ones.
  std::shared_ptr<std::atomic<bool>> closer() const { return closed_; }

  // Marks it closed as its own connection ends, so the opener's table lets it go.
  void ended() const {
    if (closed_) {
      closed_->store(true, std::memory_order_release);
    }
  }

private:
  // Whether this window, or any it lies within, has been closed.
  bool closed() const {
    if (closed_ && closed_->load(std::memory_order_acquire)) {
      return true;
    }
    for (const auto &outer : outer_) {
      if (outer->load(std::memory_order_acquire)) {
        return true;
      }
    }
    return false;
  }

  uint64_t first_ = 0;
  uint64_t count_ = 0;
  bool readOnly_ = false;
  std::shared_ptr<std::atomic<bool>> closed_;

  // The windows this one lies within, whose closing closes it too.
  std::vector<std::shared_ptr<std::atomic<bool>>> outer_;
};

// The windows one connection has opened, by an id that means something on that connection only.
// Closing one makes every later call on it fail with kCanceled; a transfer already under way
// finishes. The connection's windows close with it, since what opened them has gone.
class Windows {
public:
  Windows() = default;
  Windows(const Windows &) = delete;
  Windows &operator=(const Windows &) = delete;
  ~Windows() { closeAll(); }

  uint32_t add(std::shared_ptr<std::atomic<bool>> closer) {
    // Windows whose holders have gone, which mark themselves closed as their connections end.
    std::erase_if(opened_,
                  [](const auto &entry) { return entry.second->load(std::memory_order_acquire); });

    auto id = next_++;
    if (!next_) {
      next_ = 1;
    }
    opened_.emplace_back(id, std::move(closer));
    return id;
  }

  // How many windows this connection has open.
  size_t open() {
    std::erase_if(opened_,
                  [](const auto &entry) { return entry.second->load(std::memory_order_acquire); });
    return opened_.size();
  }

  // False if this connection opened no window with this id, or it is already closed.
  bool close(uint32_t id) {
    for (auto it = opened_.begin(); it != opened_.end(); ++it) {
      if (it->first == id) {
        it->second->store(true, std::memory_order_release);
        opened_.erase(it);
        return true;
      }
    }
    return false;
  }

  void closeAll() {
    for (auto &[id, closer] : opened_) {
      closer->store(true, std::memory_order_release);
    }
    opened_.clear();
  }

private:
  std::vector<std::pair<uint32_t, std::shared_ptr<std::atomic<bool>>>> opened_;
  uint32_t next_ = 1;
};

// How many windows a window may have open at once. A volume's file system opens one, for its
// background transfers; the bound keeps a window's holder from multiplying what it may hold of
// the driver (a connection's buffers, drivers/block/buffers.h).
constexpr size_t kMostWindowsInWindow = 4;

// Checks an openWindow call against the connection it arrives on, in its numbering: kCanceled if it
// is closed, kInvalid for no blocks, and kOutOfBounds past its end.
inline SystemCallError checkWindow(const Window &from, uint64_t first, uint64_t count,
                                   uint64_t deviceBlocks) {
  if (auto status = from.usable(); status != SystemCallError::kSuccess) {
    return status;
  }
  if (!count) {
    return SystemCallError::kInvalid;
  }
  auto reach = from.blocks(deviceBlocks);
  if ((first >= reach) || (count > reach - first)) {
    return SystemCallError::kOutOfBounds;
  }
  return SystemCallError::kSuccess;
}
// How a driver serves a connection a window opened: as it serves one the Device Manager hands it,
// with the window applied.
using Opener = std::function<void(base::Channel client, Window window)>;

// Answers an openWindow call arriving on a connection that reaches `from` of a device of
// `deviceBlocks`, recording the window in `opened` and serving it through `open`. A window opens
// windows only within itself, at most kMostWindowsInWindow at once: kOutOfBounds past that.
template <typename Context>
void answerOpenWindow(const Window &from, Windows &opened, uint64_t deviceBlocks,
                      const Opener &open, Context &context) {
  auto first = context.params().getBlock();
  auto count = context.params().getCount();
  if (auto status = checkWindow(from, first, count, deviceBlocks);
      status != SystemCallError::kSuccess) {
    context.fail(status);
    return;
  }
  if (from.windowed() && (opened.open() >= kMostWindowsInWindow)) {
    context.fail(SystemCallError::kOutOfBounds);
    return;
  }

  auto window = from.within(first, count, context.params().getReadOnly());
  auto pair = base::Channel::create();
  context.results().setWindow(opened.add(window.closer()));
  open(std::move(pair.second), window);
  context.handles.channel = std::move(pair.first);
  context.reply();
}

// Answers a closeWindow call from the windows its connection opened.
template <typename Context> void answerCloseWindow(Windows &opened, Context &context) {
  if (!opened.close(context.params().getWindow())) {
    context.fail(SystemCallError::kNotFound);
    return;
  }
  context.reply();
}
} // namespace desktop::block
