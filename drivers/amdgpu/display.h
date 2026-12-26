/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "backlight.h"
#include "bandwidth.h"
#include "carveout.h"
#include "colorblocks.h"
#include "connectors.h"
#include "cursor.h"
#include "pixelformat.h"
#include "registers.h"
#include "stream.h"
#include "surfaces.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <cstdint>
#include <display.rpc.h>
#include <display/edid.h>
#include <display/outputs.h>
#include <display/showing.h>
#include <functional>
#include <gpu.rpc.h>
#include <memory>
#include <optional>
#include <vector>

namespace desktop::amdgpu {

// What a pipe scans out when no client's buffer is shown: a linear 32-bit surface at a GPU address
// in the frame buffer, which the CPU draws. The first pipe's is firmware's, in firmware's format,
// at firmware's mode or, after starting with the lid closed, the panel's; see Limitations in the
// README.
struct Scanout {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t pitch = 0; // In pixels.
  uint64_t address = 0;

  // The first pipe's surface, if it is one this driver can show: linear, 32-bit ARGB, and its
  // rows inside the frame buffer that starts at GPU `base` and is `size` bytes long.
  static std::optional<Scanout> read(const Mmio &mmio, uint64_t base, uint64_t size,
                                     const char *&reason);

  size_t bytes() const { return size_t{pitch} * height * 4; }
};

// How a pipe reads a surface: the registers that describe its layout. Changing them takes the
// timing generator's update lock, so they change with the address at one vertical update.
struct SurfaceLayout {
  uint32_t addrConfig = 0;
  uint32_t tilingConfig = 0;
  uint32_t pitch = 0;       // SURFACE_PITCH as written, the metadata's pitch with the surface's.
  uint32_t requestSize = 0; // DCHUBP_REQ_SIZE_CONFIG.
  uint32_t control = 0;     // DCSURF_SURFACE_CONTROL: whether the pipe reads DCC metadata.
  // The pixel format, as DCSURF_SURFACE_CONFIG and CNVC_SURFACE_PIXEL_FORMAT number it.
  uint32_t format = kSurfaceFormatArgb8888;

  SurfaceTiling tiling() const {
    if (!(tilingConfig & kTilingSwModeMask)) {
      return SurfaceTiling::kLinear;
    }
    return (control & kSurfaceDccEnable) ? SurfaceTiling::kCompressed : SurfaceTiling::kTiled;
  }
  bool operator==(const SurfaceLayout &) const = default;
};

// What one pipe shows: the CPU surface its output draws into, or a buffer a client presented. The
// first pipe's starts on the surface firmware left and runs for the driver's life, restarting once
// on the panel's where the driver lights the panel firmware left dark; a later pipe's starts once
// a Pipe has lit it and stops before it is put out. One flip is in flight
// at a time. It is written, the pipe takes it at the next vertical sync, and it completes when the
// flip interrupt arrives, which calls flipped(). A buffer the pipe has flipped away from is no
// longer read. Blanking waits for the flip in flight, and while blanked the pipe reads nothing, so
// a flip completes at once and is written when the pipe is unblanked. See The display engine in
// the README.
class Presenter {
public:
  // Pipe `instance`'s, which shows nothing of its own until start().
  Presenter(base::Executor &executor, const Mmio &mmio, unsigned instance);

  unsigned instance() const { return instance_; }

  // The pipe now shows `mode`'s surface, the CPU surface, in the layout its registers hold, with
  // its timing generator at `pixelClockKhz`; its flip interrupt is enabled, and the cursor the
  // pipe last had is shown again. Presenting is taken from here on.
  void start(Scanout mode, uint32_t pixelClockKhz);

  // Before the pipe is put out: back to the CPU surface once any flip in flight has completed, so
  // nothing of a client's is read any more, and presenting refused until start(). Always true.
  base::Async<bool> stop();

  // The pixel clock the pipe's timing generator runs at, where start() was given the wrong one, as
  // the first pipe is when firmware lit a display whose clock is not the DP DTO's.
  void setPixelClock(uint32_t pixelClockKhz);

  // Between start() and stop().
  bool lit() const { return lit_; }

  const Scanout &mode() const { return mode_; }

  // How many times a second the pipe's timing shows a frame, in thousandths of a hertz, and the
  // pixel clock it runs at.
  uint32_t refreshMillihertz() const { return refreshMillihertz_; }
  uint32_t pixelClockKhz() const { return pixelClockKhz_; }

  // The layout the pipe was started in, which the CPU surface and linear buffers of its pitch are
  // shown in.
  const SurfaceLayout &linear() const { return linear_; }

  // `format`'s tiled layout for a surface `pitch` pixels to a row: the pipe's own, with the
  // swizzle, the tiling configuration and pitch amdgpu wrote for Hyprland's buffers in the laptop
  // trace, and rows fetched 8 at a time, a 256-byte block's height.
  SurfaceLayout tiled(const TiledFormat &format, uint32_t pitch) const;

  // `format`'s compressed layout for such a surface whose metadata is `metaPitch` pixels to a row:
  // the tiled one, with the metadata's pitch and DCC on in independent 64-byte blocks, as amdgpu
  // wrote them for Hyprland's buffers in the laptop's hotplug trace.
  SurfaceLayout compressed(const TiledFormat &format, uint32_t pitch, uint32_t metaPitch) const;

  // The hub's deadlines for each layout (Schedule::hub), given before start() for the layout the
  // pipe was lit in and the others: a flip that changes the layout writes its deadlines with it,
  // under the update lock. A layout given none is fetched to those of the one before it, a
  // compressed surface to the tiled one's and a tiled one to the linear one's. A pipe given none at
  // all, as the first is when firmware lit it, keeps the deadlines it was lit with whatever it
  // shows, and a change of layout changes only how many rows it fetches at a time and whether it
  // reads metadata.
  void setDeadlines(std::vector<Schedule::Setting> linear, std::vector<Schedule::Setting> tiled,
                    std::vector<Schedule::Setting> compressed);

  // While blanked, or on the way to it, presenting is refused, as it is while the pipe is not lit.
  bool blanked() const { return blanked_; }

  // Output.blank, once any flip in flight has completed, in amdgpu's order: blanking has the
  // timing generator send black from the start of a frame, then stops the pipe fetching;
  // unblanking restarts the fetch behind the black, lets a whole frame through, and only then
  // lets the pipe's pixels out again. Returns once the display shows the change. Always true.
  base::Async<bool> blank(bool blanked);

  // What a flip shows: a surface at a GPU address, in a layout, and for a compressed one the GPU
  // address of the metadata the pipe reads.
  struct Surface {
    uint64_t address = 0;
    uint64_t metadata = 0;
    SurfaceLayout layout;
  };

  // Flips to `surface` once any flip in flight has completed, and returns once it is written.
  // `done` runs when it completes. `owner` names whose buffer it is, for release(). False, with
  // `done` run at once, if the pipe stopped meanwhile.
  base::Async<bool> show(const Surface &surface, const void *owner, std::function<void()> done);

  // Flips back to the CPU surface unless it is shown or on its way. Always true.
  base::Async<bool> showSurface();

  // Returns once nothing of `owner`'s between GPU addresses `begin` and `end` is shown or on its
  // way, flipping back to the CPU surface first if something is. Always true.
  base::Async<bool> release(const void *owner, uint64_t begin = 0, uint64_t end = UINT64_MAX);

  // The flip interrupt arrived: the flip in flight, if any, has completed.
  void flipped();

  // The first pipe's, before a suspend, once nothing is in flight: the pipe blanked as for
  // Output.blank, then held until resume. Meanwhile a flip is taken as while blanked, and blank
  // waits. A later pipe is put out instead. Always true.
  base::Async<bool> suspend();

  // After the pipe was lit again from nothing, blanked, on the CPU surface in the linear layout its
  // registers now hold, which becomes the pipe's: the flip interrupt enabled, and what is shown,
  // in that layout or the tiled one made from it, programmed as the pipe unblanks, which it does
  // now unless it was blanked before the suspend. Always true.
  base::Async<bool> resume();

  // Called as each flip completes with the owner of what is now shown, or null for the CPU
  // surface.
  void onShown(std::function<void(const void *owner)> shown) { onShown_ = std::move(shown); }

  // Memory for the cursor's images, once the heap can give it: two of them, so one is written
  // while the other is read.
  static constexpr size_t kCursorMemory = 2 * kCursorBytes;
  void giveCursorMemory(const CarveOutRange &memory) { cursorMemory_ = memory; }
  bool hasCursor() const { return cursorMemory_.cpu != nullptr; }

  // Output.setCursor: shows `pixels`, `width` by `height` premultiplied little-endian 0xAARRGGBB,
  // with its hot spot where the next move puts it, from the next vertical update. Waits while the
  // display is suspended. Always true.
  base::Async<bool> setCursor(const uint8_t *pixels, uint32_t width, uint32_t height,
                              uint32_t hotspotX, uint32_t hotspotY);

  // Output.moveCursor: where the cursor's hot spot is, or hides it. Waits while the display is
  // suspended. Always true.
  base::Async<bool> moveCursor(int32_t x, int32_t y, bool visible);

  // Hides the cursor and drops its picture, so the pipe shows none until setCursor gives it
  // another. start() otherwise shows the cursor the pipe last had, as waking needs.
  void forgetCursor();

  // Output.setColor for the output the pipe shows: its DPP's degamma, gamut remap and regamma, from
  // the next vertical update while it is lit and not suspended, and otherwise from start() or
  // resume(), since lighting or waking the pipe leaves them bypassed.
  void setColor(const ColorBlocks &blocks);

private:
  struct Flip {
    Surface surface;
    const void *owner;
    std::function<void()> done;
  };

  bool holds(const void *owner, uint64_t begin, uint64_t end) const;
  // The pipe's linear layout as its registers hold it, without DCC.
  SurfaceLayout readLinear() const;
  // A tiled layout from the linear one, with metadata `metaPitch` pixels to a row if that is not
  // zero.
  SurfaceLayout fromLinear(uint32_t addrConfig, uint32_t pitch, uint32_t metaPitch) const;
  // `layout` made again from the linear one, after the linear one changed, as across a suspend.
  SurfaceLayout relayout(const SurfaceLayout &layout) const;
  // The deadlines a surface in `tiling` is fetched to, or null to keep the registers' own.
  const std::vector<Schedule::Setting> *deadlinesFor(SurfaceTiling tiling) const;
  // The pipe's flip interrupt on, after clearing any flip status it had.
  void enableFlipInterrupt();
  // The first pipe's register `first` as this pipe's: its hub's, its timing generator's, its DPP's,
  // and the cursor update lock of the output pipe it feeds.
  Register hubp(const Register &first) const;
  Register otg(const Register &first) const;
  Register dpp(const Register &first) const;
  Register cursorLock() const;
  base::Task watch(uint64_t generation);
  base::Async<bool> until(std::function<bool()> reached);
  void lock();
  void unlock();
  void program(const Surface &surface);
  void writeAddress(const Surface &surface);
  void writeDeadlines(const std::vector<Schedule::Setting> &settings);
  bool underflowed();

  // The cursor's registers, whole or just where it is, each under the cursor's update lock. Before
  // an image has been set they write nothing. Takes effect at the next vertical update.
  void programCursor();
  void placeCursorRegisters();

  // color_ into the color blocks, under the update lock.
  void programColor();

  // A table in one of a stage's RAMs, and the LUT_MODE that uses it.
  struct LoadedCurve {
    std::shared_ptr<const CurveTable> table;
    uint32_t mode = kCmCurveBypass;
  };
  struct CurveRam;
  uint32_t loadCurve(const CurveRam &ram, const std::shared_ptr<const CurveTable> &table,
                     LoadedCurve &loaded);

  base::Executor &executor_;
  const Mmio &mmio_;
  unsigned instance_;
  bool lit_ = false;
  Scanout mode_;
  SurfaceLayout linear_;
  // What the registers hold, which the pipe reads from the next vertical update.
  SurfaceLayout programmed_;
  std::vector<Schedule::Setting> linearDeadlines_;
  std::vector<Schedule::Setting> tiledDeadlines_;
  std::vector<Schedule::Setting> compressedDeadlines_;
  uint64_t underflows_ = 0;
  // The layouts the log has said the pipe scans out, a bit for each SurfaceTiling.
  unsigned announced_ = 0;
  uint64_t shown_ = 0;
  uint64_t shownMetadata_ = 0;
  SurfaceTiling shownTiling_ = SurfaceTiling::kLinear;
  const void *shownOwner_ = nullptr;
  std::optional<Flip> pending_;
  uint64_t flips_ = 0;
  bool blanked_ = false;
  // A blank or unblank is under way; flips wait for it.
  bool changing_ = false;
  // Between suspend and resume; blanking waits.
  bool suspended_ = false;
  bool showingAtSuspend_ = false;
  // What was shown while blanked, which the pipe takes as it is unblanked.
  std::optional<Surface> deferred_;
  base::Waiters settled_{executor_};
  std::function<void(const void *)> onShown_;

  // How the color blocks convert what the pipe shows, and the tables last written into the
  // degamma's and the regamma's RAMs, which a start or resume loses.
  ColorBlocks color_;
  LoadedCurve loadedDegamma_;
  LoadedCurve loadedRegamma_;

  // The cursor's memory, and what it shows. The registers go back to their defaults across a
  // suspend, so a resume writes them all again.
  CarveOutRange cursorMemory_;
  unsigned cursorSlot_ = 0;
  bool cursorImage_ = false;
  bool cursorProgrammed_ = false;
  bool cursorVisible_ = false;
  bool cursorAnnounced_ = false;
  int32_t cursorX_ = 0;
  int32_t cursorY_ = 0;
  uint32_t cursorWidth_ = 0;
  uint32_t cursorHeight_ = 0;
  uint32_t cursorHotspotX_ = 0;
  uint32_t cursorHotspotY_ = 0;
  uint32_t pixelClockKhz_ = 0;
  uint32_t refreshMillihertz_ = 0;
};

// The first pipe's display, the panel firmware lit, as an output. CPU drawing goes to a RAM
// pageset and flush copies it into the scanout, as FirmwareFb does, flipping back to it if a
// client's buffer is shown; blank is the Presenter's, with the backlight switched off behind it.
// Without a `backlight` the brightness calls answer kNoCall. The pageset is sized for firmware's
// mode or 3840x2160, whichever is larger, and costs memory only as it is written, so the pipe can
// change to another display's mode within it (showPanel).
class PanelOutput final : public rpc::Output::Service {
public:
  // `scanout` is the CPU's write-combining view of the surface `presenter` starts showing.
  PanelOutput(Presenter &presenter, volatile uint8_t *scanout, Backlight *backlight);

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

  // `caller`'s channel has ended: drops the calls it left waiting here, so its server can go idle
  // and be reaped.
  void forget(const base::rpc::Server &caller);

  // The first pipe shows a display other than the panel, whose backlight is then not this
  // output's: its brightness calls answer kNoCall.
  void dropBacklight() { backlight_ = nullptr; }

  // The first pipe shows the panel again, at the Presenter's mode from `scanout`, as when the
  // driver lights the panel firmware left dark in place of the monitor firmware lit there: black
  // until a caller draws, its brightness `backlight`'s, and a caller watching the mode hears of it
  // if it changed.
  void showPanel(volatile uint8_t *scanout, Backlight *backlight);

  // What blanking does past the picture and the backlight: `switchPanel(false)` once the output
  // is black and dark, and `switchPanel(true)` before the picture comes back.
  void onSwitch(std::function<base::Async<bool>(bool on)> switchPanel) {
    switchPanel_ = std::move(switchPanel);
  }

private:
  template <typename Context> void answer(Context &context) const;
  void copy(uint32_t x, uint32_t y, uint32_t width, uint32_t height);

  Presenter &presenter_;
  Scanout mode_;
  uint32_t generation_ = 1;
  volatile uint8_t *scanout_;
  Backlight *backlight_;
  std::function<base::Async<bool>(bool on)> switchPanel_;
  base::Pageset frame_;
  base::Vmar frameMapping_;
  uint32_t *pixels_ = nullptr;
  size_t frameSize_ = 0;
  std::vector<WatchContext> watchers_;
  display::Showing showing_;
};

// What lights a connector's output, which the driver implements once it can: the pipes, the video
// BIOS and the frame buffer memory a pipe scans out are the driver's. Calls come one at a time.
class ConnectorLighting {
public:
  // The surface a lit output's pipe scans out: the CPU's write-combining view of it, and its rows'
  // spacing in pixels.
  struct Surface {
    volatile uint8_t *cpu = nullptr;
    uint32_t pitch = 0;
  };

  // Lights `connector`'s display at `timing`, in HDR with `hdr`, showing black until the caller
  // copies a picture into `surface`, over the route routeFor gives, `link` being what verifyLink
  // found a DisplayPort display's link carries. kSuccess, or kNoCall when the driver has
  // nothing to light that mode with (see Lighting a connector in the README), kOutOfBounds when
  // no pipe is free, kNoMemory without the frame buffer memory, kUnexpected when the hardware did
  // not light.
  virtual base::Async<SystemCallError> light(const Connector &connector,
                                             const display::Timing &timing,
                                             const std::optional<dp::Link> &link, bool hdr,
                                             Surface &surface) = 0;

  // Trains `connector`'s DisplayPort display's link from the fastest link both ends take down,
  // falling back as amdgpu does when it detects such a display, and leaves the link off: the
  // fastest link that trained, or nothing. Its display must not be lit.
  virtual base::Async<std::optional<dp::Link>> verifyLink(const Connector &connector) = 0;

  // Puts `connector`'s display out and lets its surface go, after its pipe's Presenter has
  // stopped. Always true.
  virtual base::Async<bool> putOut(const Connector &connector) = 0;

  // `connector`'s link to its display, off while its picture is blanked so the display can sleep,
  // and on again before it unblanks. False if it did not come on.
  virtual base::Async<bool> powerLink(const Connector &connector, bool on) = 0;

  // `connector`'s DisplayPort display's link, as dc_link_dp_handle_link_loss restores it once the
  // sink says it lost its training: if it is lit, its link on and still lost, the link stopped and
  // started again, as blanking and unblanking stop and start it. False if it did not come back.
  virtual base::Async<bool> restoreLink(const Connector &connector) = 0;

  // What shows `connector`'s display while it is lit, or null.
  virtual Presenter *presenter(const Connector &connector) = 0;

  // `connector`'s display was put out for good rather than for a suspend, so its pipe, lit again
  // for it or another display, shows no cursor until the compositor gives it one. The compositor's
  // request to hide the cursor comes after the output is put out, which refuses it.
  virtual void forgetCursor(const Connector &connector) = 0;

protected:
  ~ConnectorLighting() = default;
};

// A connector's output: dark until the display lights it, then CPU drawing to a RAM pageset that
// flush copies into the surface its pipe scans out, flipping back to it if a client's buffer is
// shown, as the panel's output does; blanking and the cursor are its pipe's Presenter's. The
// framebuffer is sized for the largest mode an output may be lit at, kMaxWidth by kMaxHeight, and
// costs memory only as it is written. While dark, frame still answers, flush shows nothing, and
// the mode is zero.
class ConnectorOutput final : public rpc::Output::Service {
public:
  static constexpr uint32_t kMaxWidth = 3840;
  static constexpr uint32_t kMaxHeight = 2160;

  ConnectorOutput();

  // Shows `width` by `height` from `surface`, copying the whole framebuffer there, through
  // `presenter`, with `link` switching the link to the display off as it blanks and on as it
  // unblanks; or with no surface, keeps the mode while nothing is shown, as while the machine
  // sleeps. Either changes the mode's generation only if the mode changed.
  void show(uint32_t width, uint32_t height, const ConnectorLighting::Surface *surface,
            Presenter *presenter, std::function<base::Async<bool>(bool on)> link = {});

  // Dark: the mode zero, nothing shown.
  void putOut();

  bool lit() const { return width_ != 0; }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

  // What shows the display while it is lit, or null.
  Presenter *presenter() const { return surface_ ? presenter_ : nullptr; }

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

  // What Output.setColor does with a transform, for Display.configure: how the picture is converted
  // from now on.
  void convert(const ColorBlocks &blocks);

  void forget(const base::rpc::Server &caller);

private:
  template <typename Context> void answer(Context &context) const;
  void modeChanged();
  void copy(uint32_t x, uint32_t y, uint32_t width, uint32_t height);

  base::Pageset frame_;
  base::Vmar frameMapping_;
  uint32_t *pixels_ = nullptr;
  uint32_t width_ = 0;
  uint32_t height_ = 0;
  uint32_t generation_ = 1;
  std::optional<ConnectorLighting::Surface> surface_;
  Presenter *presenter_ = nullptr;
  std::function<base::Async<bool>(bool on)> link_;
  bool blanked_ = false;
  // How its picture is converted, which whatever pipe lights it is given (Output.setColor).
  ColorBlocks color_;
  std::vector<WatchContext> watchers_;
  display::Showing showing_;
};

// What serves the GPU a display connection's accelerator reaches: the driver's Callers, which know
// who opened each connection.
class Accelerators {
public:
  // A Gpu service for the accelerator asked for on `caller`, a Display connection's server: one
  // whose resources may be presented, and whose contexts are charged to the program that opened
  // that connection.
  virtual std::unique_ptr<rpc::Gpu::Service> accelerate(const base::rpc::Server &caller) = 0;

protected:
  ~Accelerators() = default;
};

// Display for the first pipe's display, output 0, at the mode it was lit in: the panel, or the
// monitor firmware lit in its place until the driver lights the panel there. And the connectors
// besides it, which it reports with what is plugged into them, and lights through the driver's
// ConnectorLighting once it has one. A connector's display that goes away puts its output out. The
// GPU is reached through accelerator, which serves each caller a Gpu service `accelerators` makes.
class AmdDisplay final : public rpc::Display::Service {
public:
  AmdDisplay(base::Executor &executor, Presenter &presenter, PanelOutput &panel,
             Accelerators &accelerators);

  // The connectors besides the panel's, once the video BIOS has named them. They must outlive this.
  void attach(const Connectors &connectors);

  // What lights connectors, once the driver has it, which a caller told kNoCall before hears of as
  // a new generation. It must outlive this.
  void attachLighting(ConnectorLighting &lighting);

  // What the connectors report has changed: a lit output whose display went or changed is put out,
  // then a new generation for Display.outputs.
  void changed();

  // Connector `identifier`'s DisplayPort display says its link lost its training: restored once
  // nothing else is changing, if it is lit (ConnectorLighting::restoreLink).
  void linkLost(uint32_t identifier);

  // Firmware lit the display on connector `identifier` on the first pipe rather than the panel,
  // which is then dark: output 0 is that display, described by its connector and EDID and not as
  // built in, and the connector's own output is not offered besides.
  void firmwareShows(uint32_t identifier);

  // The panel's EDID, which output 0 is described with while it shows the panel.
  void panelEdid(std::vector<uint8_t> edid);
  std::optional<uint32_t> firmwareShown() const { return firmwareShown_; }

  // The driver lit the panel on the first pipe in place of the display firmware lit there: output
  // 0 is the panel again, and that display's connector offers its own output.
  void panelShown();

  // Before a suspend: every lit connector's display put out, each output keeping its mode. Calls to
  // configure wait until resume. Always true.
  base::Async<bool> suspend();

  // After waking: each output lit before the suspend lit again if the same display is still
  // there, and put out if not. Always true.
  base::Async<bool> resume();

  // What shows output `identifier` while it is lit, which GpuResource.present flips: the panel's
  // pipe for output 0, and for a connector's output the pipe lighting it. Null while it is not lit,
  // and for an output the display does not have, which has() tells apart.
  Presenter *presenterFor(uint32_t identifier);
  bool has(uint32_t identifier) const { return identifier <= connectorOutputs_.size(); }

  // Every pipe's Presenter, lit or not, so a buffer about to be freed can be taken off each.
  std::vector<Presenter *> presenters();

  base::rpc::Handled outputs(OutputsContext context) override;
  base::rpc::Handled output(OutputContext context) override;
  base::rpc::Handled configure(ConfigureContext context) override;
  base::rpc::Handled accelerator(AcceleratorContext context) override;

  // `caller`'s Display channel has ended: drops the Display.outputs calls it left waiting.
  void forget(const base::rpc::Server &caller);

private:
  // A connector's output and the display and mode it was lit for, and whether in HDR, and for a
  // DisplayPort display
  // the fastest link training found it takes (ConnectorLighting::verifyLink), no lanes where none
  // trained, as of the connector's `changes` then.
  struct Lit {
    std::unique_ptr<ConnectorOutput> output;
    std::unique_ptr<display::OutputChannels> channels;
    display::Timing timing;
    bool hdr = false;
    std::vector<uint8_t> edid;
    std::optional<uint32_t> verifiedAt;
    dp::Link verified;
  };

  // The link connector `index`'s DisplayPort display was verified at, if it was since it last
  // changed.
  std::optional<dp::Link> verifiedLink(size_t index) const;
  // Verifies it, if it has such a display that was not verified since it changed, is not lit,
  // and is not the one firmware lit on the first pipe. True if it verified one.
  base::Async<bool> verify(size_t index);

  void describe(OutputsContext &context) const;
  base::Task reconcile();
  base::Task restoreLink(uint32_t identifier);
  // One change at a time: configure, reconcile, suspend and resume wait their turn.
  base::Async<bool> acquire();
  void release();
  base::Async<SystemCallError> light(size_t index, const display::Timing &timing, bool hdr);
  base::Async<bool> putOut(size_t index);

  base::Executor &executor_;
  Presenter &presenter_;
  PanelOutput &panel_;
  Accelerators &makeAccelerator_;
  display::OutputChannels panelChannels_;
  const Connectors *connectors_ = nullptr;
  ConnectorLighting *lighting_ = nullptr;
  std::vector<Lit> connectorOutputs_;
  std::optional<uint32_t> firmwareShown_;
  std::vector<uint8_t> panelEdid_;
  uint32_t generation_ = 1;
  std::vector<OutputsContext> waiting_;
  // An accelerator's server and the service it serves, destroyed server first since it refers to
  // the service.
  struct Accelerator {
    std::unique_ptr<rpc::Gpu::Service> service;
    std::unique_ptr<rpc::Gpu::Server> server;
  };
  std::vector<Accelerator> accelerators_;
  bool busy_ = false;
  bool suspended_ = false;
  base::Waiters idle_{executor_};
  // The outputs a suspend put out, which resume lights again.
  std::vector<size_t> sleeping_;
};

// How `connector`'s display, whose EDID is `edid`, is sent `timing`: over TMDS at the depth its
// clock leaves room for (tmdsFormatFor), or to a DisplayPort display over the slowest link that
// carries it (streamFor). None where nothing carries it: over TMDS, past what the display or
// the adaptor in front of it says it takes, or over DisplayPort, past what the link, `link` where
// training found it and otherwise the fastest both ends take (Connector::maxLink), or a branch
// device's HDMI port carries. In HDR (`hdr`), also none for a display that does not take HDR10, or
// one on DisplayPort that does not read what says so, and with 10 bits a component where the
// display takes them and they fit. A display on a DisplayPort connector whose AUX channel did not
// answer has a route without a link, which cannot be lit.
struct Route {
  Signal signal;
  std::optional<dp::Link> link;
};
std::optional<Route> routeFor(const Connector &connector, const display::Edid &edid,
                              const display::Timing &timing, const std::optional<dp::Link> &link,
                              bool hdr);

// A mode a connector's display can be lit at, whether its color is sent subsampled, in YCbCr 4:2:2
// since the link does not carry it in RGB, and whether it can be lit in HDR.
struct OfferedMode {
  display::Timing timing;
  bool subsampled = false;
  bool hdr = false;
};

// Those modes, as Display.outputs lists them: the detailed timings its EDID gives that have a
// route, preferred first, without interlaced ones or another of the same size and refresh rate.
std::vector<OfferedMode> offeredModes(const Connector &connector,
                                      const std::optional<dp::Link> &link = std::nullopt);
} // namespace desktop::amdgpu
