/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
#include <display/color.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <window/clipboard.h>
#include <window/cursor.h>
#include <window/drag.h>
#include <window/geometry.h>
#include <window/restore.h>
#include <window/status.h>

// The client side of services/compositor/window.capnp: connecting to the compositor, creating
// windows, holding memory to draw into, and reporting damage.
//
// Built as libwindow.so, which drawing programs link. The protocol is internal to it, so clients
// only need the generated schema to speak it directly.
namespace desktop::window {

// Window kinds, matching services/compositor/window.capnp, so clients need not include the schema.
enum class Role : uint8_t {
  kTiled,
  kPanel,
  kOverlay,
  kTrusted,
  kLock,
};

// Where the compositor places a HUD surface; see Window::openHud and Window.hud in
// services/compositor/window.capnp.
enum class HudPlacement : uint8_t {
  // Centered across, its top edge a fifth of the way down and below the panel.
  kLauncher,

  // At the right edge, under the panel, or under the top while a fullscreen window hides it.
  kNotification,

  // Over another window's content, at its size, following it: keyboard hints.
  kOver,

  // Where a notification goes, for what interrupts a person: presses reach it without giving it the
  // keyboard, which activate() does. The second shows only while the session is locked, above the
  // lock screen.
  kToast,
  kLockedToast,

  // Below the caret of the current window, or above it, or where the launcher goes if none is in
  // view. An interactive one types into that window (Compositor.insertText), which keeps the focus
  // as far as it knows. For the emoji picker.
  kCaret,
};

// How a tiled window asks to open: in its place in the layout, fullscreen, or floating. See
// Presentation in services/compositor/window.capnp.
enum class Presentation : uint8_t {
  kNormal,
  kFullscreen,
  kFloating,
};

// Keyboard and pointer events delivered to a window. Matches services/compositor/window.capnp,
// redefined so drawing programs need not include the generated schema, as with the other libraries
// here.
enum class Input {
  kKey,
  kMotion,
  kButton,
  kScroll,
  kEnter,
  kLeave,
  kFocused,
  kUnfocused,

  // The close button on the compositor-drawn frame was pressed, or with `stopping`, the computer is
  // stopping. A request, not an order: a client that ignores it keeps its window, and is asked
  // again the next time, and one that wants to close does so by closing its channel.
  kClose,

  // Queued input was lost; clear held keys, buttons and transient interaction.
  kReset,
  kRelativeMotion,
  kCaptureChanged,

  // Standard editing requests from Super+C/X/V, ordered with other input.
  kCopy,
  kCut,
  kPaste,

  // Keyboard capture began or ended, in `captured`; clear held keys on either transition.
  kKeyboardCaptureChanged,

  // Sent to the panel only. Super+Space was pressed: open or close the launcher.
  kLauncher,

  // This window's menu was asked for: its caption icon was pressed, or Super+M. Open it with
  // openMenu, or close the one open. With `dismissedPopup`, the press closed the menu, which
  // stays closed. See services/windows.md, Window menus.
  kMenu,

  // Super+, asked for this application's settings, a standard request like copy and paste.
  kSettings,

  // Super+Shift+O asked for what is selected to be opened, with Open.plumb. See
  // services/open.md#plumbing.
  kPlumb,

  // The window came on screen or went off it, as when another tab of its stack is shown or its
  // workspace is hidden. It starts shown. Hidden, it is not drawn and its commits are answered at
  // most about once a second, so a client can stop drawing until it is shown. Popups hear
  // neither.
  kShown,
  kHidden,

  // Super+A asked for everything in what has focus to be selected, a standard request like copy
  // and paste.
  kSelectAll,

  // A drag (Window::drag) came over this window's content, offered `dragActions` and holding
  // `formats`; moved in it, or was offered other actions as Shift and Control changed; or left it
  // or ended without a drop. Answer each kDragEnter and kDragMotion with acceptDrag. The pointer's
  // motion and buttons do not arrive meanwhile.
  kDragEnter,
  kDragMotion,
  kDragLeave,

  // The drag was dropped here with the action last accepted, in `dragAction`; read what it holds
  // with dropped.
  kDrop,

  // To the window a drag came from: it ended, with the action the target took in `dragAction`, or
  // none. See services/windows.md, Drag and drop.
  kDragEnded,

  // Run the command `command` names, one given with Window::setCommands, as its keys would: the
  // launcher found it. See services/windows.md, Window commands.
  kCommand,

  // Sent to the panel only. A Super key has been held alone long enough to show the guide to the
  // keys, and then it was let go or another key was pressed with it. See services/windows.md, The
  // guide to the keys.
  kGuide,
  kGuideEnd,

  // Sent to the panel only. Super+J was pressed: label the focused window's controls for activation
  // by typing, or take the labels away. See apps/shell/README.md#keyboard-hints.
  kHints,

  // What the clipboard holds changed, since this program last heard or as it took the focus:
  // clipboardFormats says what it holds now. Only a window with focus hears it. See
  // services/windows.md, Clipboard.
  kClipboardChanged,

  // Sent to the panel only. Super+Shift+V asked for the launcher's Clipboard menu. See
  // apps/shell/launcher.md#the-clipboard-menu.
  kClipboard,

  // Sent to the panel only. Super+Alt+1, 2 or 3 asked for a screenshot of the screen, of the
  // focused window, or of what a person selects. See apps/shell/README.md#screenshots.
  kScreenshotScreen,
  kScreenshotWindow,
  kScreenshotSelection,

  // A key that types was pressed or repeated with Super, with or without Shift, and the compositor
  // has no use for it: one of this window's own chords, in `key`, `keyAction`, `text` and `shift`.
  // Its release is not sent. See services/windows.md, Input.
  kChord,

  // A person looked at this window, which took away its kNew or kFailed status; chose its status,
  // which brings it forward; or answered its time-critical one, with the button whose id is in
  // `command` or with none by dismissing it, which took it away. After a button, this program may
  // bring one window forward. See Window::setStatus.
  kStatusSeen,
  kStatusChosen,
  kStatusAction,

  // Sent to the panel only. Super+; was pressed: go to the most urgent status, or from there to the
  // next. See services/status.md#the-status-key.
  kStatus,

  // Insert `text` where typing goes, as though it had been typed, though no key types it, as an
  // emoji a person chose for this window. It can be several characters, or one of several code
  // points, and holds no control characters. See services/windows.md, Inserted text.
  kText,

  // Sent to the panel only. Super+Ctrl+Space was pressed: open or close the emoji picker. See
  // apps/shell/emoji.md.
  kEmoji,
};

// Where a scroll is in the gesture that made it. Matches window.capnp's ScrollPhase, which says
// what each means: a wheel's scrolling has none, and a touchpad's begins, changes and ends, then
// coasts and ends again, which closes the gesture.
enum class ScrollPhase : uint8_t {
  kWheel,
  kBegan,
  kChanged,
  kEnded,
  kMomentum,
  kMomentumEnded,
};

// Pointer positions are in this window's logical units; relative motion is in device counts.
//
// `key` and `button` are the ordinals of the enums in drivers/keyboard.capnp and
// drivers/pointer.capnp, as numbers for the reason above. Programs with those schemas can cast them
// back; others can still distinguish press from release.
struct Event {
  Input kind = Input::kMotion;
  int32_t x = 0;
  int32_t y = 0;
  uint16_t key = 0;
  uint8_t keyAction = 0;
  uint16_t button = 0;
  uint8_t buttonAction = 0;
  // In 120ths of a wheel detent; see window.capnp's InputEvent.
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;
  ScrollPhase scrollPhase = ScrollPhase::kWheel;
  // kRelativeMotion: positive right/down, unaffected by desktop mouse speed or output scale.
  int32_t dx = 0;
  int32_t dy = 0;
  // kCaptureChanged: clear held buttons and pending relative motion on either transition.
  // kKeyboardCaptureChanged: clear held keys on either transition.
  bool captured = false;
  // A left-button press in this window's content, or a kMenu from its caption icon, dismissed its
  // popups, one of which had focus. Never set for a press on a popup.
  bool dismissedPopup = false;
  // kChord: whether Shift is held, which the window may not have seen go down.
  bool shift = false;
  // kClose: the computer is stopping, and ends this program in a few seconds, so there is no time
  // to ask a person anything.
  bool stopping = false;
  // How many pixels past those of `x` and `y` the pointer is: its pixel in the window is
  // pixelsAt(x, scale) + pastX.
  int16_t pastX = 0;
  int16_t pastY = 0;
  // kKey and kChord: the UTF-8 the key types, empty if none; see window.capnp's InputEvent. kText:
  // what to insert.
  std::string text;
  // When the input behind it reached the machine, in microseconds on the monotonic clock, or zero
  // for an event the compositor made; see window.capnp's InputEvent.
  uint64_t time = 0;
  // kDragEnter and kDragMotion: the actions a drop may take now, as window/drag.h's bits. kDrop and
  // kDragEnded: the one taken, or kDragNone. kDragEnter: the formats the drag holds.
  uint8_t dragActions = 0;
  uint8_t dragAction = 0;
  std::vector<std::string> formats;
  // kDragEnded of a drag that carried a window, released over nothing that took it: the place a
  // window of this program goes, opened there by open() or moved there by place(); zero for none.
  // See services/windows.md, Carrying a window.
  uint32_t placement = 0;
  // kCommand: the id of the command to run.
  std::string command;
};

// A drag's icon: its size in logical units, at most kMaximumDragIcon a side, and the point of it
// on the pointer's tip. No size means no icon.
struct DragIcon {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t hotspotX = 0;
  uint32_t hotspotY = 0;
};

// The window's configuration from the compositor: logical units and a scale, never pixels, since a
// window's size and its pixel count are different things. `fullscreen` says the window covers the
// display without its frame, which a person or Window::setFullscreen decides.
//
// `largestWidth` and `largestHeight` are the most content a floating window may have on the
// screen, which setSize holds a size within, and `resized` says a person has resized this window by
// its frame since it opened, for a client that sizes it to what it shows to stop at.
//
// `colorPrimaries` are those of the space the window's output composes in, with sRGB's curve:
// pixels drawn in it and described as Color::kPreferred (Window::setColor) are shown as they are,
// and others are converted into it. sRGB's where the output composes in sRGB.
//
// `headroom` is how many times brighter than ordinary white the window's output gets for a window
// that asks, one unless it shows HDR. A built-in panel's changes with its brightness.
//
// `refreshMillihertz` and `slowestRefreshMillihertz` are the fastest and slowest the window's
// output refreshes, in thousandths of a hertz: equal at a fixed rate, apart with variable refresh,
// and both zero where the output reports none. See Window.configure in
// services/compositor/window.capnp.
struct Configuration {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t scale = kUnitScale;
  uint32_t generation = 0;
  bool fullscreen = false;
  uint32_t largestWidth = 0;
  uint32_t largestHeight = 0;
  bool resized = false;
  display::color::Primaries colorPrimaries = display::color::kSrgb;
  uint32_t refreshMillihertz = 0;
  uint32_t slowestRefreshMillihertz = 0;
  float headroom = 1;

  uint32_t pixelWidth() const { return pixelsFor(width, scale); }
  uint32_t pixelHeight() const { return pixelsFor(height, scale); }
};

// The memory this window draws into, mapped and sized to the configuration. Opaque 0xXXRRGGBB
// pixels, or premultiplied 0xAARRGGBB ones for a translucent window (Window::setTranslucent).
struct Surface {
  uint32_t *pixels = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0; // bytes between rows
  bool premultiplied = false;

  bool valid() const { return pixels != nullptr; }

  uint32_t *rowAt(uint32_t y) const {
    return reinterpret_cast<uint32_t *>(reinterpret_cast<unsigned char *>(pixels) +
                                        static_cast<size_t>(y) * stride);
  }
};

// How a buffer of video samples becomes colors, as a decoder describes its pictures: the matrix,
// BT.601, BT.709 or BT.2020's non-constant luminance; whether the samples use the whole range
// rather than video's narrower one; and whether each is two bytes, of which the ten highest bits
// are used, rather than one. See services/windows.md, Buffers of video samples.
struct Samples {
  enum class Matrix : uint8_t { kBt601, kBt709, kBt2020 };
  Matrix matrix = Matrix::kBt709;
  bool fullRange = false;
  bool tenBits = false;

  bool operator==(const Samples &) const = default;
};

// GPU memory holding video samples, as a decoder on the GPU leaves a picture: `width` by `height`
// samples of luma, `stride` bytes a row from `offset` bytes into the memory, and chroma half as
// wide and high, rounded up, `chromaStride` bytes a row from `chromaOffset`, the samples Planes
// holds, becoming colors as `samples` says. The chroma lies in the memory `chromaMemory` stands
// for, as the luma's descriptor does, where a driver gives it so, and in the luma's for -1. Each
// plane is tiled as the DRM format modifier `modifier` says, zero for linear. See
// Window::attachSamples.
struct GpuSamples {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t offset = 0;
  uint32_t stride = 0;
  uint32_t chromaOffset = 0;
  uint32_t chromaStride = 0;
  Samples samples;
  int chromaMemory = -1;
  uint64_t modifier = 0;
};

// GPU memory holding pixels, as a program on the GPU draws a window: `width` by `height` of them,
// 0xXXRRGGBB, or with `translucent`, premultiplied 0xAARRGGBB, or with `tenBits`, ten bits a
// component, `stride` bytes a row from `offset` bytes into the memory, tiled as the DRM format
// modifier `modifier` says, zero for linear. `planes` are where the modifier's memory planes after
// the pixels are, in order. See Window::attachPixels.
struct GpuPixels {
  struct Plane {
    uint32_t offset = 0;
    uint32_t pitch = 0;
  };
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t offset = 0;
  uint32_t stride = 0;
  bool translucent = false;
  bool tenBits = false;
  uint64_t modifier = 0;
  std::vector<Plane> planes;
};

// The memory a buffer of video samples is written into: luma `width` by `height` samples, and
// chroma half as wide and high, rounded up, each pair of samples the blue difference then the red,
// each plane's rows `stride` bytes apart.
struct Planes {
  uint8_t *luma = nullptr;
  uint32_t lumaStride = 0;
  uint8_t *chroma = nullptr;
  uint32_t chromaStride = 0;
  uint32_t width = 0;
  uint32_t height = 0;

  bool valid() const { return luma && chroma; }
};

// A writable lease. Before committing, initialize every pixel age() does not vouch for: all of them
// when it is 0. Surface pointers are usable only while this frame owns the lease.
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
  // The planes of a frame of video samples (Window::acquire with Samples); invalid for pixels.
  Planes planes() const;
  const Configuration &configuration() const { return configuration_; }

  // How many of this window's commits ago the surface's contents were presented: 1 for the latest
  // commit, 2 for the one before, and so on. Redrawing what the commits since then damaged brings
  // it up to the latest image. 0 means the contents are unspecified: a new buffer, one whose last
  // lease was dropped or rejected, or one last presented for another configuration generation.
  // See services/windows.md, Client frames.
  uint32_t age() const { return valid() ? age_ : 0; }

private:
  struct Storage;
  Frame(std::shared_ptr<Storage> storage, Configuration configuration, uint32_t age);
  void discard();

  std::shared_ptr<Storage> storage_;
  Configuration configuration_;
  uint32_t age_ = 0;
  friend class Window;
};

enum class CommitResult { kPresented, kReconfigured, kFailed };

inline constexpr size_t kMaximumTitleBytes = 4096;

// A popup's anchor or granted area, in its owner's logical content coordinates.
struct PopupArea {
  int32_t x = 0, y = 0;
  uint32_t width = 0, height = 0;
};

// Which side of its anchor a popup opens on; see Window::openPopup and PopupPlacement in
// services/compositor/window.capnp.
enum class PopupPlacement : uint8_t {
  // Below the anchor, or above where below has no room: a list or menu from a control.
  kBelow,
  // Right of the anchor, its top level with the anchor's, or left where the right has no room: a
  // submenu beside its item.
  kRight,
  // The same, preferring the left: a submenu of one that had to open on the left.
  kLeft,
};

// Where the panel shows a workspace, by the identifier Compositor.workspaces gives it, as a
// rectangle of the panel's logical content coordinates. See Window::setWorkspaceTargets.
struct WorkspaceTarget {
  uint32_t workspace = 0;
  Rectangle area;

  bool operator==(const WorkspaceTarget &) const = default;
};

// As many workspace targets as there can be workspaces.
inline constexpr size_t kMaximumWorkspaceTargets = 32;

// How many surfaces a window may have embedded at once; see Window::embed.
inline constexpr size_t kMaximumEmbedded = 4;

// How many buffers of GPU memory a surface embedded in a window may have attached at once
// (Window::attach): as many as a decoder on the GPU decodes pictures into, so that each is attached
// once and shown as often as a picture is decoded into it. The memory is the attaching program's.
inline constexpr size_t kMaximumEmbeddedAttached = 32;

// One of a window's commands, as Window::setCommands gives it: what the launcher finds and the
// guide to the keys lists. See services/compositor/window.capnp's WindowCommand and
// library/ui/commands.md.
struct Command {
  std::string id;
  std::string title;
  std::vector<std::string> keywords;

  // As library/ui/commands.md writes a chord, or empty.
  std::string keys;
  bool enabled = true;

  // Whether a command that turns something on and off is on; empty for any other.
  std::optional<bool> checked;
  bool destructive = false;

  // The submenu it is in, whether a separator comes before it, and whether a toggle is one of a
  // set; see library/ui/commands.md#menus.
  std::string menu;
  bool separated = false;
  bool radio = false;

  bool operator==(const Command &) const = default;
};

// The most commands a window gives, the longest id, the longest title, keyword or keys, and the
// most keywords a command has.
inline constexpr size_t kMaximumCommands = 256;
inline constexpr size_t kMaximumCommandId = 64;
inline constexpr size_t kMaximumCommandText = 256;
inline constexpr size_t kMaximumKeywords = 16;

// How many channels to a window's controls Compositor.automate keeps waiting for the window to take
// them (Window::automation) before refusing more.
inline constexpr size_t kMaximumAutomationWaiting = 4;

// Owned by one executor thread. Only one acquisition/lease/commit may be active at a
// time; input and configuration watches may run concurrently. See services/windows.md.
class Export Window {
public:
  explicit Window(base::Executor &executor);
  ~Window();

  // Call stop, then Executor::drain, then close. Keep the Window and everything its coroutines
  // reference alive until draining finishes.
  void stop();
  void close();

  Window(const Window &) = delete;
  Window &operator=(const Window &) = delete;

  // Opens a window of one of the kinds in services/compositor/window.capnp: a tiled application
  // window, the single undecorated desktop panel, an overlay the client positions, or the trusted
  // window the compositor centers. An overlay starts one logical unit wide at the top left and is
  // placed with setGeometry, which only overlays may call.
  //
  // kFullscreen asks for a tiled window to open fullscreen. The person can take it out and put it
  // back with Super+Enter, and where they left its application's windows outweighs the request.
  // kFloating opens it floating in the middle, apart from what is remembered for its application's
  // other windows. False for a panel or overlay asking for either.
  //
  // `placement`, from a kDragEnded of a drag of this program's that carried a window, opens a
  // tiled window where that drag was released, in place of `presentation`; one that lapsed or was
  // used is ignored. See services/windows.md, Carrying a window.
  //
  // `entry`, for a tiled window, is the id of a launch entry the program keeps for itself
  // (open::keepEntry), such as a browser's for a web application: the window is for that entry,
  // with its name and icon, and goes back where that entry's windows were rather than its
  // program's. Empty for the program's own window. A window for an entry it does not keep has the
  // program's name and icon, and goes back where others opened with that name were.
  //
  // Opening a tiled window first joins the program's application's single instance, once
  // (open::join, services/open.md#single-instances): a copy started while the instance runs hands
  // it an empty opening and ends here, and the instance's later openings bring its newest tiled
  // window forward unless the program follows them itself (open::follow).
  //
  // `restore`, for a tiled window, is the restore id of a window of the program's that is asleep,
  // as an opening given to its running instance names one (open::Opening::restore): this window
  // takes that one's place, whatever else it asks for. The first tiled window of a program opened
  // to come back to one (open::restoring) does without being told. See setRestore.
  base::Async<bool> open(const char *title, Role role = Role::kTiled,
                         Presentation presentation = Presentation::kNormal, uint32_t placement = 0,
                         std::string entry = {}, std::string restore = {});

  // Opens the panel of one output, by the identifier Compositor.outputs gives it, as a shell does
  // for each output in use. open() with Role::kPanel opens the first output's.
  base::Async<bool> openPanel(const char *title, uint32_t output);

  // Changes the caption and this window's tab in a stack. Empty clears it. False if not open,
  // stopped, or above kMaximumTitleBytes. Acknowledges the change without waiting for presentation;
  // configuration and content buffers are unchanged.
  base::Async<bool> setTitle(std::string_view title);

  // What the pixels of the window's next commit and later ones are (Window.setColor): a standard
  // space's primaries with sRGB's transfer function, or kPreferred, the space its output composes
  // in. A window that never says is sRGB. False if not open or refused. See
  // services/color.md, Describing a window's pixels.
  enum class Color { kSrgb, kDisplayP3, kAdobeRgb, kBt2020, kPreferred };
  base::Async<bool> setColor(Color color);

  // The same for HDR pixels: a standard space's primaries, not kPreferred, with the transfer
  // function `hdr` names. The compositor tone maps them to what the display shows. Luminances are
  // in cd/m², 1 to 10000, or zero where the content does not say: the diffuse white, 203, which the
  // display shows as white; and the brightest it holds, 1000.
  struct Hdr {
    enum class Curve { kPq, kHlg };
    Curve curve = Curve::kPq;
    float referenceWhite = 0;
    float peak = 0;
  };
  base::Async<bool> setColor(Color primaries, const Hdr &hdr);

  // Requests an overlay's position and size in logical units, and returns where the compositor put
  // it, which may be smaller or moved in to keep it on screen. False for a non-overlay window or a
  // refused request.
  //
  // A size change arrives through the normal configuration path: wait on reconfigured() before
  // acquiring a frame for that size. Moving without resizing changes no configuration, so
  // reconfigured() continues waiting. The reply acknowledges placement rather than presentation.
  base::Async<bool> setGeometry(int32_t x, int32_t y, uint32_t width, uint32_t height,
                                Rectangle *granted = nullptr);

  // Opens `dialog` as a dialog of this window: framed, floating centered over this one, and modal
  // to it until it closes. `dialog` must not be open. Size it with setSize. False if this window
  // is not open, is an overlay, or the compositor refused.
  //
  // A `modeless` one is not modal and never takes the keyboard: this window keeps its presses and
  // its focus, while the dialog shows what they choose, as a file's preview does. See
  // services/windows.md#dialogs.
  base::Async<bool> openDialog(Window &dialog, const char *title, bool modeless = false);

  // Opens a dialog of this window as openDialog does, but returns its channel rather than drawing
  // it, for another process to draw: the Open service draws file dialogs this way. The dialog is
  // charged to this window's process. Invalid if this window is not open or the compositor refused.
  base::Async<base::Channel> makeDialog(const char *title);

  // Opens a floating window of the program's as open does, and returns its channel as makeDialog
  // does, for a program with no window for another process's dialog to be over.
  static base::Async<base::Channel> makeWindow(base::Executor &executor, const char *title);

  // Opens an undecorated popup anchored to this window, which may itself be an interactive popup,
  // as a menu opens a submenu. `popup` must not be open. `placement` chooses the side of the
  // anchor, and the popup is constrained to the output. `granted` is owner-relative. Focus leaving
  // the chain of popups it is in, or owner movement/hiding, requests closure; focus moving within
  // the chain does not, so a client closes a submenu whose menu is clicked itself. A new
  // interactive popup replaces this window's interactive one. See services/windows.md.
  // `tooltip` accepts a visible unfocused owner and creates a passive surface: no keyboard
  // focus, pointer hit testing, popups or focus restoration. It replaces only this window's
  // tooltip. Owner movement/hiding still closes it.
  base::Async<bool> openPopup(Window &popup, PopupArea anchor, uint32_t width, uint32_t height,
                              PopupArea *granted = nullptr, bool tooltip = false,
                              PopupPlacement placement = PopupPlacement::kBelow);

  // Moves or resizes this window, a popup openPopup opened, where openPopup would have put it for
  // these arguments, without closing it. A new size arrives through the configuration path.
  // `granted` is owner-relative. A hidden popup keeps the place for when it is shown. False for any
  // other window or a refused request. See services/windows.md, Anchored popups.
  base::Async<bool> placePopup(PopupArea anchor, uint32_t width, uint32_t height,
                               PopupArea *granted = nullptr,
                               PopupPlacement placement = PopupPlacement::kBelow);

  // Hides this window, a popup openPopup opened, or shows it again, without closing it. Hidden, it
  // is not drawn, takes no input, gives up focus, withdraws its own popups, and stays open while
  // its owner moves or hides. Shown, it goes where it was last placed, relative to where its owner
  // is now, replaces the owner's popup or tooltip as a new one does, takes focus if interactive,
  // and shows its last commit until the next. `granted` is owner-relative. False for any other
  // window or a refused request, as for showing one whose owner is hidden or, for an interactive
  // popup, unfocused.
  base::Async<bool> setPopupShown(bool shown, PopupArea *granted = nullptr);

  // Opens `menu` as this window's menu: a popup, with a popup's focus and dismissal, that the
  // compositor places with its top left corner below the caption icon, or at the content's top left
  // without a caption. `menu` must not be open. setSize changes its size later, and it is placed
  // again by the same rule. `granted` is owner-relative. False if this window is an overlay, is not
  // focused or shown, or the compositor refused. See services/windows.md, Window menus.
  base::Async<bool> openMenu(Window &menu, uint32_t width, uint32_t height,
                             PopupArea *granted = nullptr);

  // Opens `hud` as a HUD surface of this window, which must be the panel: an overlay with no frame
  // that the compositor places by `placement`, above every other window, fullscreen ones included.
  // `hud` must not be open. An interactive one takes keyboard focus and gives it back to the window
  // that had it when it closes; a passive one takes no input. setSize changes its size later, and
  // it is placed again by the same rule. `granted` is in output coordinates. kOver lays it over the
  // content of the window `over` names, at that window's size, which `width` and `height` are not.
  // False if this window is not the panel or the compositor refused. See services/windows.md, HUD
  // surfaces.
  base::Async<bool> openHud(Window &hud, uint32_t width, uint32_t height, HudPlacement placement,
                            bool interactive, PopupArea *granted = nullptr, uint32_t over = 0);

  // Says where this window, which must be the panel, shows each workspace, replacing what it said
  // before: a window dragged by its caption or tab and dropped on one is sent to that workspace.
  // Empty says there are none. False if this window is not the panel, or for more than
  // kMaximumWorkspaceTargets. See services/windows.md, Workspaces.
  base::Async<bool> setWorkspaceTargets(std::span<const WorkspaceTarget> targets);

  // Says what this window's commands are, replacing what it said before, for the launcher to find
  // while it is the current window and the guide to the keys to list; the compositor sends kCommand
  // for one the launcher chose. False if the compositor refused them: more than kMaximumCommands,
  // an id that is empty, longer than kMaximumCommandId, repeated or not lower-case letters, digits
  // and hyphens, an empty title, a text longer than kMaximumCommandText, more than kMaximumKeywords
  // keywords, or text that is not UTF-8. See services/windows.md, Window commands.
  base::Async<bool> setCommands(std::span<const Command> commands);

  // Says what this window's program is doing, which its tab, its workspace's button and the bar
  // show as a mark, in place of what it said before; kNone takes it away. Gives the state it is
  // taken as: kNone for a kNew or kFailed one while a person is looking at the window, since there
  // is nothing to tell them. Nothing if the compositor refused it, as it does one problemOf
  // objects to, or for the panel, an overlay or a dialog. See services/status.md.
  base::Async<std::optional<StatusState>> setStatus(Status status);

  // Says how this program comes back to this window after the computer restarts, in place of what
  // it said before: what it is then opened with, under an id that stays the window's, which
  // restoreId() gives when `restore` has none. Call it whenever that changes; it is forgotten as
  // the window closes, and nothing is kept for a program not opened as itself, which `kept`, if
  // given, says. False if the compositor refused it, as it does one acceptable() objects to, an id
  // another open window of the program's has, or for the panel, an overlay or a dialog.
  // forgetRestore() says that this window does not come back, whatever it said before. One a
  // program says nothing of may, as services/restore.md says.
  base::Async<bool> setRestore(Restore restore, bool *kept = nullptr);
  base::Async<bool> forgetRestore();

  // The restore ids of this program's windows that are asleep, so that it can let go of what else
  // it keeps for windows that are no more; nothing if the compositor could not say.
  base::Async<std::optional<std::vector<std::string>>> asleep();

  // The id this window is restored by: the one it was opened with, the last setRestore was given,
  // or one made for it. The same each time the window comes back, and fit for a file's name, so
  // what else the window held can be kept under it.
  const std::string &restoreId();

  // Asks for this window's content size in logical units while it floats, and returns what the
  // granted width and height. A floating window or dialog takes it at once, which arrives
  // through the configuration path; a tiled one keeps it for when it is floated. A fullscreen
  // window keeps its normal placement and preferred size, returning the display content size.
  // A HUD surface or a menu takes the size at once and is placed again. False for the panel and
  // other overlays, or a refused request.
  base::Async<bool> setSize(uint32_t width, uint32_t height, uint32_t *grantedWidth = nullptr,
                            uint32_t *grantedHeight = nullptr);

  // Asks for this window to enter or leave fullscreen, as Super+Enter does, and sets `fullscreen`
  // to whether it is once the compositor has handled it. A person can still take it out and put it
  // back, so follow Configuration::fullscreen, which a reconfiguration brings with the new size,
  // rather than what was asked for. Entering needs a shown window that is focused or owns the
  // focused popup, or a modeless dialog whose parent is. False for the panel, an overlay or a modal
  // dialog, or a refused request. See services/windows.md, Layout and decorations.
  base::Async<bool> setFullscreen(bool enabled, bool *fullscreen = nullptr);

  // Brings this window forward and gives it focus, showing its workspace and its tab, as a person
  // choosing it would. Only once the program has been allowed to, which the Open service does as it
  // gives a running single instance an opening; false otherwise, or for the panel, an overlay or a
  // dialog. See services/windows.md, Activation.
  base::Async<bool> activate();

  // Sets the cursor shown over this window's content, by name in the Cursors icon set (the
  // constants in <icons/cursors.h>, such as icons::cursors::kText). Empty means the arrow. False if
  // the compositor has no cursor by that name, leaving the previous one.
  base::Async<bool> setCursor(std::string_view name);
  // Says where the caret is that typing goes to, in logical units of the content, whether or not
  // the window has the focus, so that what the desktop shows for typing there, as the emoji picker,
  // opens beside it. Empty for none, as at first. Call it when that changes. False on refusal. See
  // services/windows.md, Inserted text.
  base::Async<bool> setCaret(const Rectangle &caret);
  // Shows what is beneath a translucent window (setTranslucent) through smoked glass, blurred and
  // darkened. `plain`, 0xAARRGGBB and not premultiplied, is drawn beneath the window instead where
  // the compositor draws no effects. Null for neither, as at first. False on refusal. See
  // services/windows.md, Translucent windows.
  base::Async<bool> setBackdrop(std::optional<uint32_t> plain);
  // Sets the cursor over this window's content to a picture instead: `width` by `height`
  // premultiplied pixels (0xAARRGGBB), rows packed, the hotspot in its own pixels, and `scale` how
  // many of its pixels make a logical unit, in 120ths, as a frame's. The compositor resamples it to
  // the output. No pixels hide the cursor; setCursor goes back to a named one. False on refusal,
  // as for a picture over kMaximumCursorSide or kMaximumCursorBytes.
  base::Async<bool> setCursorImage(std::span<const uint32_t> pixels, uint32_t width,
                                   uint32_t height, uint32_t hotspotX, uint32_t hotspotY,
                                   uint32_t scale);
  // Requests relative pointer capture. Observe kCaptureChanged on input for its lifetime.
  // False on refusal; see services/windows.md for capture policy and motion units.
  base::Async<bool> setRelativePointer(bool enabled);
  // Requests every key while focused, Super and the compositor's shortcuts included, except
  // Super+Escape, which ends it. Observe kKeyboardCaptureChanged on input for its lifetime. False
  // on refusal; see services/windows.md.
  base::Async<bool> setKeyboardCapture(bool enabled);
  // The clipboard shared by this compositor session's windows, held in each format the last write
  // offered (window/clipboard.h). Writing replaces every format; text alone is plain text, and
  // empty text or no items clears the clipboard. `options` say whether the copy joins the history
  // and when it expires. Writes of more than kMaximumClipboardBytes of data or
  // kMaximumClipboardFormats formats are refused; past kInlineClipboardBytes they travel in a
  // pageset, which these make and read. A read gives the data in one format, or plain text, empty
  // when the clipboard does not hold it, and leaves `into` unchanged on failure. clipboardFormats
  // lists the formats it holds, in the order the write gave them, with their sizes and the
  // clipboard's generation, which changes whenever what it holds does, and also leaves `into`
  // unchanged on failure. kClipboardChanged arrives as it changes while this window has focus.
  // Stop cancels pending calls; keep this Window alive until the executor has drained. See
  // services/windows.md, Clipboard.
  base::Async<bool> writeClipboard(std::string_view text, ClipboardOptions options = {});
  base::Async<bool> writeClipboard(std::vector<ClipboardItem> items, ClipboardOptions options = {});
  base::Async<bool> readClipboard(std::string &into);
  base::Async<bool> readClipboard(std::string_view format, std::string &into);
  base::Async<bool> clipboardFormats(std::vector<std::string> &into);
  base::Async<bool> clipboardFormats(std::vector<ClipboardFormat> &into,
                                     uint64_t *generation = nullptr);
  // Drag and drop (services/windows.md, Drag and drop). drag starts dragging `items`, held to the
  // clipboard's bounds, out of this window, offering `actions` (window/drag.h's bits) for their
  // drop; the window must hold the left button it pressed in its content, as one that saw the
  // pointer go far enough from a press does. With an icon size, `icon`, which must not be open, is
  // opened as the window shown under the pointer until the drag ends, for the caller to draw and to
  // close once it hears kDragEnded. False on refusal, as when the button has already come up.
  // `files`, files and folders this program sees, are handed to the program whose window the drag
  // is dropped on, which sees them from then on (window/drag.h's DragFile); their paths count
  // toward the clipboard's bytes. `carries` says the drag carries a window of this program, as a
  // tab torn out of a strip does, which a release over nothing that takes it places: kDragEnded
  // then has a placement for open() or place() (services/windows.md, Carrying a window).
  // acceptDrag answers a kDragEnter or kDragMotion with the action a drop there would take, or
  // kDragNone. dropped reads what a drag dropped here holds, after kDrop, leaving `into` as it
  // was on failure; files it carried are this program's by the time it answers. cancelDrag ends a
  // drag this window started without a drop.
  base::Async<bool> drag(std::vector<ClipboardItem> items, uint8_t actions, DragIcon size = {},
                         Window *icon = nullptr);
  base::Async<bool> drag(std::vector<ClipboardItem> items, std::vector<DragFile> files,
                         uint8_t actions, DragIcon size = {}, Window *icon = nullptr,
                         bool carries = false);
  base::Async<bool> acceptDrag(uint8_t action);
  base::Async<bool> dropped(std::vector<ClipboardItem> &into);
  base::Async<bool> cancelDrag();
  // Moves this tiled window where a drag of this program's that carried a window was released,
  // as dropping its caption there would, given the kDragEnded's placement. False for one that
  // lapsed, was used or is another program's, and for a window that is not tiled or is a dialog.
  base::Async<bool> place(uint32_t placement);
  // Waits for a program given `windows:automate` to ask for this window's controls
  // (Compositor.automate) and returns this window's end of the channel it asked for, on which the
  // window serves Automation (library/automation/automation.capnp); call it again for the next.
  // Calling it is what offers the controls. Invalid on refusal, as for the trusted window, or once
  // the window is stopped. See services/windows.md, Automation.
  base::Async<base::Channel> automation();
  // Takes ownership of an existing dedicated Window channel.
  base::Async<bool> attach(base::Channel channel);
  // Another channel to this window, for code that draws it on its own thread, such as a Vulkan
  // surface (<window/vulkan.h>). Invalid on failure. See Window.connect in window.capnp.
  base::Async<base::Channel> connect();

  // A surface embedded in this window for another program to draw into, as a film's decoder draws
  // its pictures: the channel, which that program attaches a Window to, and the identifier
  // placeEmbedded takes. The channel is invalid on failure. The surface is drawn beneath this
  // window's buffer, so it shows only where a translucent window (setTranslucent) leaves its pixels
  // transparent. It shows nothing until it is placed, and goes when this window does, or with this
  // window's next commit after its channel closes. See Window.embed in window.capnp and
  // services/windows.md, Embedded surfaces.
  struct Embedding {
    base::Channel channel;
    uint32_t surface = 0;
  };
  base::Async<Embedding> embed();

  // Places an embedded surface beneath `area` of this window's buffer, in its pixels, from the next
  // commit on; an empty area takes it off. False for a surface that has gone.
  base::Async<bool> placeEmbedded(uint32_t surface, Rectangle area);
  bool valid() const;
  const Configuration &configuration() const { return configuration_; }

  // Returns an invalid frame on failure or overlapping acquisition. Dropping a
  // frame without submitting it makes its buffer available for another acquisition.
  base::Async<Frame> acquire();
  // A frame `width` by `height` pixels rather than the configuration's, for a surface embedded in a
  // window (Window::embed), whose buffers the compositor scales to its area whatever their size.
  // Buffers of other sizes are retired as the configuration's are.
  base::Async<Frame> acquire(uint32_t width, uint32_t height);
  // A frame of video samples rather than pixels, `width` by `height`, which the compositor makes
  // colors of as `samples` says, as it draws them. For a surface embedded in a window, which shows
  // a film. Buffers of pixels, or of other samples, are retired as those of another size are.
  base::Async<Frame> acquire(uint32_t width, uint32_t height, Samples samples);

  // Makes the GPU memory `descriptor` stands for (libgpu's desktop_gpu_resource_export), which is
  // left open, as is `layout.chromaMemory`, a buffer of this window holding video samples as
  // `layout` says, which the compositor samples in place as it draws them: for a surface embedded
  // in a window, showing a film decoded on the GPU. The buffer's identifier, which commit(uint32_t)
  // shows, or 0 on failure, with `error`, if given, the reason: kNoCall where the compositor
  // composes on the CPU, kInvalid for a layout it does not sample, and kNoMemory past the buffers
  // the window may have. See Window.attach in window.capnp.
  base::Async<uint32_t> attachSamples(int descriptor, const GpuSamples &layout,
                                      SystemCallError *error = nullptr);
  // Makes the GPU memory behind `resource`, a channel to a GpuResource of the GPU the compositor
  // composes with, a buffer of this window holding pixels as `layout` says, for a window drawn on
  // the GPU. Answers as attachSamples does.
  base::Async<uint32_t> attachPixels(base::Channel resource, GpuPixels layout,
                                     SystemCallError *error = nullptr);
  // Shows a buffer attachSamples or attachPixels gave, whose memory must be finished, as
  // commit(Frame) shows a frame. The buffer it replaces, once the compositor stops reading it, is
  // among those released() gives.
  base::Async<CommitResult> commit(uint32_t attached, const Rectangle *damage, size_t count);
  // The attached buffers the compositor has stopped reading since this was last called, as the
  // answers to the commits that replaced them say: their memory may be written again.
  std::vector<uint32_t> released();
  // Disposes of an attached buffer. False while it is shown, and for one this window does not have.
  base::Async<bool> release(uint32_t attached);

  // Makes later acquisitions premultiplied 0xAARRGGBB buffers, which the compositor blends over
  // what is beneath, or opaque ones again. Buffers of the other kind are not reused. See
  // services/windows.md, Translucent windows.
  void setTranslucent(bool translucent) { translucent_ = translucent; }
  bool translucent() const { return translucent_; }

  // Says with later commits that a translucent buffer is translucent only where surfaces embedded
  // in this window are placed (embed), and opaque around them, so the compositor draws nothing
  // below the window there. See `opaqueAround` on Window.commit in window.capnp.
  void setOpaqueAround(bool opaque) { opaqueAround_ = opaque; }
  bool opaqueAround() const { return opaqueAround_; }

  // Consumes the lease. Damage is relative to the last accepted image, in pixels.
  // A configuration change requires acquiring and fully redrawing a new frame.
  //
  // The commit carries the newest input time input() has returned, which tells the compositor this
  // frame is the one that shows that input; see library/trace.md#input-to-photon.
  base::Async<CommitResult> commit(Frame frame, const Rectangle *damage, size_t count);

  // The latest, in microseconds on the monotonic clock, the next commit can arrive and make the
  // next refresh, as the last commit's answer predicted, or zero where nothing predicts one. See
  // Window.commit.
  uint64_t deadline() const { return deadline_; }

  // When the frame before the last one committed reached the screen, in microseconds on the
  // monotonic clock, as the last commit's answer said, or zero where it was not shown. A frame's
  // own time comes with the next commit's answer. See Window.commit.
  uint64_t shown() const { return shown_; }

  // The latest refresh of the window's output, in microseconds on the monotonic clock, and how
  // often the output refreshes at fastest, in thousandths of a hertz: for drawing by a clock of the
  // caller's own, kept in step with the refreshes. `refresh` is zero where the compositor knows of
  // none, and `refreshMillihertz` where the output reports no rate. None if the window could not
  // ask. See Window.refreshed.
  struct Refreshed {
    uint64_t refresh = 0;
    uint32_t refreshMillihertz = 0;
  };
  base::Async<std::optional<Refreshed>> refreshed();

  // Waits for a new configuration, without allocating buffers or invalidating held memory.
  base::Async<bool> reconfigured();

  // Reads the configuration as it is now, as after setSize, whose answer may come before the
  // configuration it made. A change it reads is one reconfigured() no longer waits for.
  base::Async<bool> refreshConfiguration();
  base::Async<bool> input(std::vector<Event> &into);

private:
  base::Async<bool> configure(uint32_t since);
  // Releases available buffers of another size than `width` by `height`, or the configuration's
  // for zero, or that hold other than `samples`, or pixels for none.
  base::Async<bool> retire(uint32_t width = 0, uint32_t height = 0,
                           std::optional<Samples> samples = std::nullopt);
  base::Async<Frame> acquireAs(uint32_t width, uint32_t height, std::optional<Samples> samples);
  // Marks the buffers a commit's answer released: acquired ones available again, and attached ones
  // given by released().
  void noteReleased(std::span<const uint32_t> identifiers);
  // open() and openPanel(): the window asked of the compositor, and attached.
  base::Async<bool> create(const char *title, Role role, Presentation presentation, uint32_t output,
                           uint32_t placement = 0, std::string entry = {},
                           std::string restore = {});
  // The channel of a new window, as Compositor.createWindow gives it.
  static base::Async<base::Channel> make(base::Executor &executor, const char *title, Role role,
                                         Presentation presentation, uint32_t output,
                                         uint32_t placement, std::string entry,
                                         std::string restore);
  base::Async<bool> tellRestore(Restore restore, bool *kept = nullptr);
  struct State;

  base::Executor &executor_;
  std::unique_ptr<State> state_;
  Configuration configuration_;
  std::vector<std::shared_ptr<Frame::Storage>> buffers_;
  // Commits presented on this connection, numbering them for Frame::age.
  uint64_t commits_ = 0;
  // The newest input time input() returned, and the last commit's deadline and shown time.
  uint64_t input_ = 0;
  uint64_t deadline_ = 0;
  uint64_t shown_ = 0;
  bool acquiring_ = false;
  bool stopped_ = false;
  bool translucent_ = false;
  bool opaqueAround_ = false;
  std::string restoreId_;
};
} // namespace desktop::window
