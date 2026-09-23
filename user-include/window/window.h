/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Drawing into a window
 *   Desktop Window Library
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>
#include <memory>
#include <string_view>
#include <vector>
#include <window/geometry.h>

// The client half of services/compositor/window.capnp: opening the compositor, making a window,
// holding memory to draw into, and saying what changed in it.
//
// libwindow.so, which a program that draws links. The interface it speaks is inside that object, so
// a client needs the generated schema only if it means to speak it directly.
namespace desktop::window {

// Which kind of window to open. The same three services/compositor/window.capnp names, spelled here
// so that a client need not include the schema to ask for one.
enum class Role : uint8_t {
  kTiled,
  kPanel,
  kOverlay,
};

// What a window is told about the keyboard and the pointer. The same set
// services/compositor/window.capnp carries, named again so that a program drawing into a window
// does not have to have the generated schema -- the arrangement every other library here has.
enum class Input {
  kKey,
  kMotion,
  kButton,
  kScroll,
  kEnter,
  kLeave,
  kFocused,
  kUnfocused,

  // Somebody pressed close on the frame the compositor draws around this window. A request and not
  // an order: a client that ignores it keeps its window, and one that means to go closes its own
  // channel, which is what destroys the window.
  kClose,

  // Queued input was lost; clear held keys, buttons and transient interaction.
  kReset,
};

// One of them, in this window's own logical units.
//
// `key` and `button` are the ordinals of the enums drivers/keyboard.capnp and drivers/pointer.capnp
// declare, carried as numbers for the reason above. A program that already has those schemas casts
// them back; one that does not can still tell a press from a release.
struct Event {
  Input kind = Input::kMotion;
  int32_t x = 0;
  int32_t y = 0;
  uint16_t key = 0;
  uint8_t keyAction = 0;
  uint16_t button = 0;
  uint8_t buttonAction = 0;
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;
};

// What the compositor said this window is. Logical units and a scale, never pixels -- how big a
// window is and how many pixels it is made of are two different questions.
struct Configuration {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t scale = kUnitScale;
  uint32_t generation = 0;

  uint32_t pixelWidth() const { return pixelsFor(width, scale); }
  uint32_t pixelHeight() const { return pixelsFor(height, scale); }
};

// The memory this window draws into, mapped and the size the configuration asks for.
struct Surface {
  uint32_t *pixels = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0; // bytes between rows

  bool valid() const { return pixels != nullptr; }

  uint32_t *rowAt(uint32_t y) const {
    return reinterpret_cast<uint32_t *>(reinterpret_cast<unsigned char *>(pixels) +
                                        static_cast<size_t>(y) * stride);
  }
};

// A writable lease. Initialize the entire surface before committing; reused contents are
// unspecified. Surface pointers are usable only while this frame owns the lease.
class Export Frame {
public:
  Frame();
  ~Frame();
  Frame(Frame &&) noexcept;
  Frame &operator=(Frame &&) noexcept;
  Frame(const Frame &) = delete;
  Frame &operator=(const Frame &) = delete;

  bool valid() const;
  Surface surface() const;
  const Configuration &configuration() const { return configuration_; }

private:
  struct Storage;
  Frame(std::shared_ptr<Storage> storage, Configuration configuration);
  void discard();

  std::shared_ptr<Storage> storage_;
  Configuration configuration_;
  friend class Window;
};

enum class CommitResult { kPresented, kReconfigured, kFailed };

// Owned by one executor thread. Only one acquisition/lease/commit may be active at a
// time; input and configuration watches may run concurrently. See services/windows.md.
class Export Window {
public:
  explicit Window(base::Executor &executor);
  ~Window();

  // Stop, Executor::drain, then close. Keep the Window
  // and everything those coroutines reference alive until draining finishes.
  void stop();
  void close();

  Window(const Window &) = delete;
  Window &operator=(const Window &) = delete;

  // Opens a window of one of the three kinds services/compositor/window.capnp describes: a tiled
  // application window, the singleton undecorated desktop panel, or an overlay a client places
  // itself. An overlay starts a single logical unit across at the top left and goes where
  // setGeometry says; nothing else may call that.
  base::Async<bool> open(const char *title, Role role = Role::kTiled);

  // Where this overlay goes, in logical units, and where the compositor put it -- which may be
  // smaller or further in, because the rectangle is held inside the screen. False for a window that
  // is not an overlay, and for one the compositor refused.
  //
  // The size to draw into arrives through the ordinary configuration path afterwards, so a caller
  // that moved a window waits on reconfigured() before acquiring a frame for the new size.
  base::Async<bool> setGeometry(int32_t x, int32_t y, uint32_t width, uint32_t height,
                                Rectangle *granted = nullptr);

  // The cursor shown while the pointer is over this window's content, by its name in the Cursors
  // icon set -- the constants in <icons/cursors.h>, such as icons::cursors::kText. Empty is the
  // arrow. False for a name the compositor has no cursor for, which leaves the last one in place.
  base::Async<bool> setCursor(std::string_view name);
  // Takes ownership of an existing dedicated Window channel.
  base::Async<bool> attach(base::Channel channel);
  bool valid() const;
  const Configuration &configuration() const { return configuration_; }

  // Returns an invalid frame on failure or overlapping acquisition. Dropping a
  // frame without submitting it makes its buffer available for another acquisition.
  base::Async<Frame> acquire();

  // Consumes the lease. Damage is relative to the last accepted image, in pixels.
  // A configuration change requires acquiring and fully redrawing a new frame.
  base::Async<CommitResult> commit(Frame frame, const Rectangle *damage, size_t count);

  // Updates configuration without allocating buffers or invalidating held memory.
  base::Async<bool> reconfigured();
  base::Async<bool> input(std::vector<Event> &into);

private:
  base::Async<bool> configure(uint32_t since);
  base::Async<bool> retire();
  struct State;

  base::Executor &executor_;
  std::unique_ptr<State> state_;
  Configuration configuration_;
  std::vector<std::shared_ptr<Frame::Storage>> buffers_;
  bool acquiring_ = false;
  bool stopped_ = false;
};
} // namespace desktop::window
