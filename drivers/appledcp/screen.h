/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The outputs of a Mac's displays
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "accelerator.h"
#include "engine.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <cstdint>
#include <display.rpc.h>
#include <display/outputs.h>
#include <display/showing.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace desktop::apple_dcp {
// What an output is for as long as its driver runs.
struct Connector {
  uint32_t identifier = 0;
  std::string name;

  // The built-in display, whose light the coprocessor controls, and the part of its first rows its
  // camera is in, or empty.
  bool builtIn = false;
  Rectangle camera;

  // The largest picture it is ever given to show.
  uint32_t width = 0;
  uint32_t height = 0;
};

// One output: a frame programs draw in, two pictures of it that take turns on the screen, and what
// a GPU drew in place of them.
class Screen final : public rpc::Output::Service {
public:
  Screen(base::Executor &executor, Engine &engine, base::Device device, Connector connector);

  const Connector &connector() const { return connector_; }

  // Serves it on `channel`.
  void serve(base::Channel channel) { channels_.serve(executor_, std::move(channel), *this); }

  // What is connected and what that can show, which is what the coprocessor says without the modes
  // too large. The display's preferred mode is first. Nothing disconnects it.
  void connect(const std::vector<Mode> &modes, std::vector<uint8_t> edid);
  void disconnect();
  bool connected() const { return !modes_.empty(); }
  const std::vector<Mode> &modes() const { return modes_; }
  const std::vector<uint8_t> &edid() const { return edid_; }

  // The mode it is lit in, if it is.
  const std::optional<Mode> &lit() const { return lit_; }

  // The mode a setting asks for, if there is one, with variable refresh if it asks for that.
  std::optional<Mode> find(uint32_t width, uint32_t height, uint32_t refresh,
                           uint32_t minimumRefresh) const;

  // Lights it in one of its modes, with the frame as it is, or puts it out. The first time, what
  // the boot loader shows can be kept until the first frame, as the mode is `alreadyOn`.
  base::Async<bool> light(const Mode &mode);
  base::Async<bool> putOut();
  void alreadyOn(const Mode &mode);

  // Shows what a GPU drew, in rows `stride` apart from `offset` into the buffer, in place of the
  // frame, and returns once it is on the screen. It stays there, and the buffer with it, until
  // something else does. One without the rows beside the camera is shown below them, and they are
  // black. `owner` is who showing() takes it to be from.
  struct Part {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t offset = 0;
    bool tenBits = false;
  };
  base::Async<SystemCallError> showBuffer(std::shared_ptr<GpuBuffer> buffer, Part part,
                                          const void *owner);

  base::rpc::Handled mode(ModeContext context) override;
  base::rpc::Handled frame(FrameContext context) override;
  base::rpc::Handled flush(FlushContext context) override;
  base::rpc::Handled watch(WatchContext context) override;
  base::rpc::Handled blank(BlankContext context) override;
  base::rpc::Handled showing(ShowingContext context) override;
  base::rpc::Handled brightness(BrightnessContext context) override;
  base::rpc::Handled setBrightness(SetBrightnessContext context) override;
  base::rpc::Handled setCursor(SetCursorContext context) override;
  base::rpc::Handled moveCursor(MoveCursorContext context) override;
  base::rpc::Handled setColor(SetColorContext context) override;

private:
  // One of the two pictures, and where it is behind the frame.
  struct Picture {
    Memory memory;
    std::vector<Rectangle> stale;
  };

  template <typename Context> void answer(Context &context);
  void forget(const base::rpc::Server &caller);
  void become(std::optional<Mode> mode);
  bool makeRoom();
  Rectangle clip(Rectangle rectangle) const;
  base::Async<bool> present();
  base::Async<bool> presentAgain();
  void shown(std::shared_ptr<GpuBuffer> buffer, const Engine::Picture &picture);
  void retire();
  base::Async<bool> show(const std::optional<Engine::Picture> &picture);

  base::Executor &executor_;
  Engine &engine_;
  base::Device device_;
  const Connector connector_;
  std::vector<Mode> modes_;
  std::vector<uint8_t> edid_;
  std::optional<Mode> lit_;
  uint32_t stride_ = 0;
  uint32_t generation_ = 1;

  base::Pageset frame_;
  base::Vmar frameMapping_;
  const uint8_t *pixels_ = nullptr;
  Picture pictures_[2];
  bool front_ = false;

  // What is on the screen in place of the frame, if something is.
  std::shared_ptr<GpuBuffer> buffer_;
  Engine::Picture bufferPicture_;
  std::vector<std::shared_ptr<GpuBuffer>> retired_;

  // Pictures too small for the mode, one of which may be on the screen until the next is.
  std::vector<Memory> outgrown_;

  uint16_t level_ = UINT16_MAX;
  bool lightDue_ = true;
  bool blanked_ = false;
  std::vector<WatchContext> watchers_;
  display::Showing showing_;
  display::OutputChannels channels_;

  // Held by whatever the coprocessor is doing for a caller.
  base::AsyncMutex turn_;
};

// The display of the class: the outputs there are.
class Displays final : public rpc::Display::Service {
public:
  explicit Displays(base::Executor &executor)
      : executor_(executor), accelerator_(executor, *this), turn_(executor) {}

  // In the order of their identifiers.
  void add(Screen &screen);

  // The one with an identifier, or null.
  Screen *find(uint32_t identifier) const;

  // Serves it on `channel`.
  void serve(base::Channel channel);

  // Something outputs() describes is not as it was.
  void changed();

  base::rpc::Handled outputs(OutputsContext context) override;
  base::rpc::Handled output(OutputContext context) override;
  base::rpc::Handled configure(ConfigureContext context) override;
  base::rpc::Handled accelerator(AcceleratorContext context) override;

private:
  template <typename Context> void describe(Context &context);

  base::Executor &executor_;
  std::vector<Screen *> screens_;
  uint32_t generation_ = 1;
  std::vector<OutputsContext> waiting_;
  std::vector<std::unique_ptr<rpc::Display::Server>> callers_;
  Accelerator accelerator_;
  base::AsyncMutex turn_;
};
} // namespace desktop::apple_dcp
