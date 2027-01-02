@0x8dae1c1ad9403dd8;

using Rpc = import "/base/rpc/desktop.capnp";
using Keys = import "/keyboard.capnp";
using Pointers = import "/pointer.capnp";
using Statuses = import "/status.capnp";
using Restores = import "/restore.capnp";

# A changed rectangle of a buffer, in the buffer's pixels.
#
# Pixels rather than logical units, since a logical rectangle must be rounded outward by the
# receiver, which either copies unchanged pixels or leaves one stale. The client knows exactly which
# pixels it wrote.
#
# Clipped to the buffer rather than rejected, so a caller that rounded outward need not get the
# arithmetic exactly right.
struct Damage {
  x @0 :UInt32;
  y @1 :UInt32;
  width @2 :UInt32;
  height @3 :UInt32;
}

# How a window buffer's pixels are laid out. The client names one in Window.acquire and
# Window.attach; for attach, a DRM format modifier says how the pixels are tiled. See
# services/windows.md, Buffers drawn on a GPU, for which each takes.
enum PixelFormat {
  # Opaque, four bytes a pixel in little-endian 0xXXRRGGBB, as the display takes them. The unused
  # byte is ignored.
  xrgb8888 @0;

  # Translucent, four bytes a pixel in little-endian 0xAARRGGBB with the color premultiplied by the
  # alpha. The compositor blends it over what is beneath. See services/windows.md, Translucent
  # windows.
  argb8888 @1;

  # Opaque, four bytes a pixel in little-endian 0bXXRRRRRRRRRRGGGGGGGGGGBBBBBBBBBB: ten bits a
  # component, as the display takes them, for pixels that eight would band. The unused two bits are
  # ignored. Attached GPU buffers only. See services/color.md, Window buffers in ten bits.
  xrgb2101010 @2;

  # Video samples rather than pixels, as a decoder gives them: a plane of luma, a byte a sample, and
  # a plane of chroma, half as wide and high, rounded up, a pair of bytes for each pair of columns
  # and rows, the blue difference first: in pages of its own from Window.acquire, and Window.attach's
  # one plane after the luma. How they become colors is what those calls' `matrix` and `fullRange`
  # say, and the compositor converts them as it draws them. See services/windows.md, Buffers of video
  # samples.
  nv12 @3;

  # The same, two bytes a sample, little-endian, of which the ten highest bits are used.
  p010 @4;
}

# The matrix by which a buffer of video samples' luma and chroma become red, green and blue: one of
# ITU-T H.273's, BT.2020's being its non-constant luminance.
enum SampleMatrix {
  bt601 @0;
  bt709 @1;
  bt2020 @2;
}

# One of a GPU buffer's memory planes after its pixels, as Vulkan's vkGetImageSubresourceLayout
# gives it for a layout named by a DRM format modifier: where it starts in the memory, and its
# rows' pitch. For AMD's DCC these hold the compression metadata, and the pitch is in pixels of the
# surface rather than bytes.
struct BufferPlane {
  offset @0 :UInt32;
  pitch @1 :UInt32;
}

# Keyboard and pointer events a window receives.
enum InputKind {
  # A key went down, came up, or repeated. Sent to the focused window.
  key       @0;

  # The pointer moved inside this window.
  motion    @1;

  # A pointer button went down or came up, with the pointer's position.
  button    @2;

  # The wheel turned.
  scroll    @3;

  # The pointer entered or left this window. Entry carries the position, since otherwise the window
  # would not learn it until the next motion.
  enter     @4;
  leave     @5;

  # This window gained or lost keyboard focus. Focus is decided by the compositor, not requested by
  # clients.
  focused   @6;
  unfocused @7;

  # A request to close this window, sent when the user presses the close button on the frame the
  # compositor draws around it, or with InputEvent.stopping as the computer stops.
  #
  # A request, not an order. The window belongs to the client until its channel closes, and the
  # client decides what closing means (saving, prompting or refusing); nothing here can force a
  # client that does not respond. One that keeps its window is asked again the next time. Replayed
  # after queue overflow until it is read.
  #
  # Delivered on the input queue rather than as a separate call so it stays ordered after keys typed
  # before it.
  close     @8;

  # Queued input was lost. Clear held keys/buttons and transient interaction.
  # The next events restore the current window focus and pointer capture states.
  reset     @9;
  relativeMotion @10;
  captureChanged @11;

  # Standard editing requests from Super+C/X/V, delivered to the focused window.
  # Ordered with other input and discarded on queue overflow like key events.
  copy @12;
  cut @13;
  paste @14;

  # This window gained or lost keyboard capture, in `captured`; see setKeyboardCapture. Clear
  # held keys on either transition.
  keyboardCaptureChanged @15;

  # Sent to the panel only. Super+Space was pressed: open the launcher, or close it if it is open.
  # See apps/shell/launcher.md.
  launcher @16;

  # This window's menu was asked for: its caption icon was pressed, or Super+M while it or its
  # popup had focus. The window opens its menu with Window.menu, or closes the one it has open.
  # `dismissedPopup` says the press that sent it took focus from this window's popup, which closed
  # it, so the menu stays closed rather than opening again. See services/windows.md, Window menus.
  menu @17;

  # Super+, was pressed while this window or its popup had focus: show this application's
  # settings. A standard request like copy and paste, ordered with other input.
  settings @18;

  # Super+Shift+O was pressed while this window had focus: send what is selected in it to the Open
  # service to be opened (Open.plumb). A standard request like copy, ordered with other input. See
  # services/open.md#plumbing.
  plumb @19;

  # This window came on screen or went off it: a tab of its stack was shown in its place, its
  # workspace was hidden, or another window took the screen in fullscreen. A window starts shown,
  # and hears only changes. Hidden, it is not drawn and its commits are answered at most about once
  # a second, so a client can stop drawing until it is shown again. A popup hears neither, since
  # its owner hiding withdraws it. See services/windows.md, Input.
  shown @20;
  hidden @21;

  # Super+A was pressed while this window or its popup had focus: select everything in what has
  # keyboard focus. A standard request like copy, ordered with other input.
  selectAll @22;

  # A drag (Window.drag) came over this window's content, at `x` and `y`, offered `dragActions`,
  # with `formats` naming what it holds; moved within it, or was offered other actions as Shift and
  # Control changed; or left it, or ended without a drop. The window answers each dragEnter and
  # dragMotion with Window.acceptDrag. The pointer's motion and buttons do not reach the window
  # meanwhile. See services/windows.md, Drag and drop.
  dragEnter @23;
  dragMotion @24;
  dragLeave @25;

  # The drag was dropped here, at `x` and `y`, with the action this window last chose, in
  # `dragAction`. What it holds is read with Window.dropped.
  drop @26;

  # To the window a drag came from: it ended, with the action the target took in `dragAction`, or
  # none when nothing took it or it was canceled. A move leaves the source to remove what it moved,
  # where the target has not. A drag that carried a window and was released where nothing took it
  # has `placement`.
  dragEnded @27;

  # Run the command `command` names, one this window gave with Window.setCommands, as its own keys
  # would: the launcher found it there (Compositor.runCommand). A command the window no longer has,
  # or that cannot run now, is ignored. See services/windows.md, Window commands.
  command @28;

  # Sent to the panel only. A Super key has been held alone long enough to show the guide to the
  # keys, and then it was let go or another key was pressed with it, which hides it. See
  # services/windows.md, The guide to the keys.
  guide @29;
  guideEnd @30;

  # Sent to the panel only. Super+J was pressed: label the focused window's controls for activation
  # by typing, or take the labels away. See apps/shell/README.md#keyboard-hints.
  hints @31;

  # What the clipboard holds changed: sent to the focused window as it changes, and to a window
  # that takes the focus after a change its program has not been told of. Window.clipboardFormats
  # says what it holds now. A program without focus hears nothing. See services/windows.md,
  # Clipboard.
  clipboardChanged @32;

  # Sent to the panel only. Super+Shift+V was pressed: open the launcher at the clipboard's history.
  # See apps/shell/launcher.md#the-clipboard-menu.
  clipboard @33;

  # Sent to the panel only. Super+Alt+1, 2 or 3 was pressed: take a screenshot of the screen, of the
  # focused window, or of what a person selects, with Compositor.screenshot. See
  # apps/shell/README.md#screenshots.
  screenshotScreen @34;
  screenshotWindow @35;
  screenshotSelection @36;

  # A key that types was pressed or repeated with Super while this window had focus, with or without
  # Shift, and the compositor has no use for it: one of the window's own chords, as Super+F finds.
  # `key`, `keyAction`, `text` and `shift` say which. Its release, and Super's own press and
  # release, are not sent. Ordered with other input. See services/windows.md, Input.
  chord @37;

  # What a person did with this window's status (Window.setStatus): they looked at the window, which
  # took away a `new` or `failed` one; they chose the status, which brought the window forward; or
  # they answered a time-critical one from its toast, with the button whose id is in `command`, or
  # with none by dismissing it, which took the status away. A button also lets the program bring one
  # window forward (Compositor.allowActivation). See services/status.md.
  statusSeen @38;
  statusChosen @39;
  statusAction @40;

  # Sent to the panel only. Super+; was pressed: go to the most urgent status, or from there to the
  # next. See services/status.md#the-status-key.
  status @41;

  # Insert `text` where typing goes, as though it had been typed, though no key types it: what a
  # person chose for this window from the desktop's own surfaces (Compositor.insertText). It can be
  # several characters, or one of several code points, and holds no control characters. Ordered with
  # other input. See services/windows.md, Inserted text.
  text @42;

  # Sent to the panel only. Super+Ctrl+Space was pressed: open the emoji picker, or close it if it is
  # open. See apps/shell/emoji.md.
  emoji @43;
}

# Where a scroll is in the gesture that made it, for `scroll` events.
#
# A wheel turns in detents with no beginning or end. Two fingers on a touchpad begin a scroll, move
# it and lift; a flick then leaves the content coasting, slowing to a stop, until it stops or a
# finger lands. The compositor coasts, so a client moves content by each event's distance in every
# phase. A client that acts on a gesture as a whole, as a horizontal swipe going back or forward
# does, reads where it begins and ends. See services/windows.md, Input.
enum ScrollPhase {
  # A wheel's scrolling, which is in no gesture.
  wheel @0;

  # The first scroll of a touchpad's fingers, with the distance they moved.
  began @1;

  # Fingers that began a scroll moved it further.
  changed @2;

  # The fingers stopped scrolling: they lifted, or another landed or pressed the pad. No distance.
  ended @3;

  # The content coasting after the fingers flicked it, with the distance it moved.
  momentum @4;

  # The gesture is over, any coasting with it. Follows every `ended`, at once when nothing coasts,
  # and closes the gesture. No distance.
  momentumEnded @5;
}

# One input event.
#
# Flat rather than a union, like PointerEvent: callers switch on the kind and read two fields, which
# a union would only make longer.
struct InputEvent {
  kind @0 :InputKind;

  # The pointer position in this window's logical units. Logical rather than buffer pixels, since
  # the client lays out in the units `configure` gave it and hit-tests against that layout. Damage
  # is in pixels because it describes memory. `pastX` and `pastY` say which of a unit's pixels the
  # pointer is on.
  x @1 :Int32;
  y @2 :Int32;

  # For `key` and `chord`. Uses drivers/keyboard.capnp's enums, since a key is the same whether a
  # driver reports it or a window receives it.
  key @3 :Keys.Key;
  keyAction @4 :Keys.KeyAction;

  # For `button`, from drivers/pointer.capnp for the same reason.
  button @5 :Pointers.Button;
  buttonAction @6 :Pointers.ButtonAction;

  # For `scroll`, in 120ths of a wheel detent: positive is away from the user and to the right.
  #
  # A notch of a wheel is 120. A touchpad reports the fraction its fingers moved, frame by frame,
  # so a client that moves content by the distance scrolls smoothly, and one that acts in steps
  # (a list a row at a time) adds them up to 120 before it does. The unit is Windows' WHEEL_DELTA
  # and Wayland's value120.
  #
  # Every event of a touchpad's gesture goes to the window it began in, until `momentumEnded`,
  # wherever the pointer goes meanwhile.
  scrollVertical @7 :Int32;
  scrollHorizontal @8 :Int32;
  scrollPhase @19 :ScrollPhase;
  # Relative device counts, positive right/down. No cursor speed, bounds or output scale.
  dx @9 :Int32;
  dy @10 :Int32;
  # For captureChanged and keyboardCaptureChanged; clear held buttons and pending relative motion,
  # or held keys, on either transition.
  captured @11 :Bool;

  # True on a left-button press in the content of the window a chain of popups belongs to that
  # takes focus from one of them, and on a `menu` from a press on the caption icon that did. The
  # popups are dismissed by that press; a press on one of the popups dismisses none.
  # Clients can consume a press on its trigger to avoid reopening it, even if the popup's
  # closure has already reached its own input queue.
  dismissedPopup @12 :Bool;

  # For `key` and `chord`: the UTF-8 the key types under the compositor's keyboard layout, Shift and
  # Caps Lock, whatever Control and Alt are doing; empty for a release, a modifier and a key whose
  # meaning is not text. Clients read this rather than map keys themselves. See
  # services/windows.md#keyboard-text. For `text`, what to insert.
  text @13 :Text;

  # When the input that made this event reached the machine, in microseconds on the monotonic clock:
  # the interrupt that brought it, as the device's driver reported (see drivers/keyboard.capnp).
  # Zero for events the compositor makes itself, such as focus changes and close requests. A window
  # passes the newest it has read back with its next commit; see commit.
  time @14 :UInt64;

  # For dragEnter and dragMotion, the actions the drop may take now: window/drag.h's bits, copy 1,
  # move 2 and link 4. For drop and dragEnded, the one taken, or 0 for none.
  dragActions @15 :UInt8;
  dragAction @16 :UInt8;

  # For dragEnter, the formats the drag holds, as Window.drag's items name them.
  formats @17 :List(Text);

  # For `command`, the id of the command to run, and for `statusAction`, the button's.
  command @18 :Text;

  # For dragEnded, where a drag that carried a window (Window.drag's `carries`) was released over
  # nothing that took it: the place a window of this program opened with Compositor.createWindow's
  # `placement`, or moved with Window.place, goes. Zero for none.
  placement @20 :UInt32;

  # For `chord`, whether Shift is held. A window may not have seen it go down, since the compositor
  # keeps the keys pressed while Super is held.
  shift @21 :Bool;

  # For `close`, the computer is stopping (Compositor.closeAll), and ends the program in a few
  # seconds whatever it does with its window, so a question would not be answered in time.
  stopping @22 :Bool;

  # How many pixels past those of `x` and `y` the pointer is, for a client that needs its exact
  # pixel, which is window::pixelsAt(x, scale) + pastX. Zero at a scale of 1.0; at 2.0, zero or one.
  pastX @23 :Int16;
  pastY @24 :Int16;
}

# The kind of window, which determines its placement and decoration.
#
# Fixed at creation. Placement and membership in the tiled layout are decided then, and changing
# kind would mean moving a window between arrangements while its client draws into it.
enum WindowRole {
  # A tiled application window with a compositor frame. The screen is a tree of splits with a stack
  # of these at each leaf, showing one at a time; see services/windows.md.
  tiled @0;

  # An undecorated desktop surface above the tiled area of one output, which createWindow names:
  # one an output, claimed by the first client to ask for that output's. It reserves 29 logical
  # units there, more for a larger UI font. See apps/shell/README.md.
  panel @1;

  # A client-positioned surface above everything else, with no frame: a menu or a popup. A dialog
  # is a window's, from Window.dialog.
  #
  # Outside the layout, so it takes no space and moves nothing. It is drawn last and hit-tested
  # first, and its position is set with setGeometry rather than chosen by the compositor.
  overlay @2;

  # The trusted path: an undecorated surface on which the system asks the person something only
  # they may answer, as whether an application may do what it declares. The compositor centers it
  # at the size setSize asks for and draws it above every other window, HUD surfaces included, over
  # a shade across the whole screen, which no other window could draw. While it is open it has
  # keyboard focus, every other window is modal to it, and pointer and keyboard capture end. A key
  # or button reaches it only once it has been on screen for half a second, and then only if its
  # press did. One at a time. See services/windows.md, The trusted path.
  trusted @3;

  # The lock screen: placed, drawn and given input as a trusted window is, but shown only while the
  # session is locked (Compositor.lock), when it is the one window shown on any output and the
  # only one input reaches. Only a program given `windows:lock` may make one, one at a time. See
  # services/windows.md, The locked session.
  lock @4;
}

# How a tiled window asks to open. A person can still move it anywhere else afterward.
enum Presentation {
  # In the tree, or where one of its application's windows was; see services/windows.md, Where
  # windows go back to.
  normal @0;

  # Fullscreen, as if Super+Enter were pressed on it once it opened, so a person can still take it
  # out and put it back. A request, not an order: where it goes back to a place one of the
  # application's windows in the workspace left, it is fullscreen or not as a person left that.
  # Window.setFullscreen asks later.
  fullscreen @1;

  # Floating in the middle of the area below the panel, at half its width and height until its
  # client sizes it with Window.setSize: for a window beside the application's own, such as its
  # settings. Like a dialog, it is outside what the compositor remembers for the application, so
  # nothing remembered or chosen for the application's other windows moves it, and where a person
  # leaves it moves none of them. See services/windows.md, Floating windows.
  floating @2;
}

# Which side of its anchor a popup opens on; see Window.popup.
enum PopupPlacement {
  # Below the anchor, or above it where below has no room: a list or menu from a control.
  below @0;

  # Right of the anchor with its top level with the anchor's, or left of it where the right has no
  # room: a submenu beside the item that opens it.
  right @1;

  # The same, preferring the left: a submenu of one that had to open on the left.
  left @2;
}

# Where the compositor places a HUD surface; see Window.hud.
enum HudPlacement {
  # Centered across the output, its top edge a fifth of the way down and never under the panel, so
  # a surface that grows or shrinks keeps its top where it was. For the launcher.
  launcher @0;

  # At the right edge just under the panel, or under the top of the output while a fullscreen window
  # hides the panel. For volume and brightness notifications.
  notification @1;

  # Over the content of the window Window.hud's `over` names, at its size, following it as it moves
  # and closing when it closes or goes off screen. For keyboard hints.
  over @2;

  # Where a notification goes, for what interrupts a person: an interactive one that takes presses
  # without taking the keyboard, which Window.activate gives it, and keeps until another window is
  # pressed or it closes.
  toast @3;

  # The same, shown only while the session is locked, above the lock screen, which keeps the
  # keyboard. Anyone can read it.
  lockedToast @4;

  # Below the caret of the current window (Window.setCaret), or above it where below has no room, and
  # where `launcher` goes if that window has none in view. It stays there as the caret moves. An
  # interactive one types into that window, with Compositor.insertText: it borrows the keyboard, so
  # the window is not told `unfocused` and keeps what a person is typing in as it is, and it closes
  # once that window is gone or off screen. For the emoji picker.
  caret @5;
}

# One composition pass: drawing the damaged rectangles, then presenting them. For measuring the
# compositor; see services/windows.md, Measuring composition.
struct CompositionPass {
  # Counts passes from 1, so a caller asks for those after the last it saw.
  sequence @0 :UInt64;

  # Drawing the damage, and presenting it: on the CPU, the pass's one Output.flush round trip
  # with every rectangle. Nothing is presented while the display is blanked.
  compositeMicroseconds @1 :UInt32;
  presentMicroseconds @2 :UInt32;

  # The damaged rectangles drawn, and the pixels they cover.
  rectangles @3 :UInt32;
  pixels @4 :UInt64;

  # For a pass on the GPU, how long the GPU took to draw it, which presenting includes. Zero on the
  # CPU, or where the device cannot time its work.
  gpuMicroseconds @5 :UInt32;

  # The pass composed nothing: the display showed a fullscreen window's buffer as it is. See
  # services/windows.md, Showing a buffer as it is.
  scannedOut @6 :Bool;

  # For a pass on the GPU, how long before the refresh it aimed for it was to start, and whether it
  # missed that refresh. Zero and false for a pass that was not aimed at one, as on the CPU. See
  # services/windows.md, Backends.
  marginMicroseconds @7 :UInt32;
  missedRefresh @8 :Bool;

  # When the pass began, in microseconds on the monotonic clock, so a reader can tell how often
  # passes ran and line them up with a trace.
  began @9 :UInt64;
}

# One form of what the clipboard holds: its format, a MIME type such as "text/plain", and its
# bytes. See Window.writeClipboard.
# What Graphite keeps in GPU memory for a context or a recorder, in bytes: its resources counted
# against its budget, in use or not, the part of them nothing uses, which a trim frees, and the
# budget, past which it frees what nothing uses as it goes.
struct GraphiteMemory {
  kept @0 :UInt64;
  unused @1 :UInt64;
  budget @2 :UInt64;
}

# What the compositor holds in GPU memory, without the driver's own; see services/windows.md, GPU
# memory.
struct CompositorMemory {
  # Whether any output composes on the GPU. When none does, the rest is zero and empty.
  onGpu @0 :Bool;

  # What Graphite keeps for the GPU device's context, and for the recorder that wraps window
  # buffers.
  context @1 :GraphiteMemory;
  wrapping @2 :GraphiteMemory;

  # One for each output composing on the GPU.
  outputs @3 :List(OutputMemory);

  struct OutputMemory {
    # The identifier Compositor.outputs gives.
    output @0 :UInt32;

    # Its swapchain's images: their pixels, without the driver's rounding.
    swapchain @1 :UInt64;

    # What Graphite keeps for the output's recorder, and of that, the uploads of images drawn that
    # were not on the GPU, and how many there are.
    recorder @2 :GraphiteMemory;
    uploads @3 :UInt64;
    uploadCount @4 :UInt32;
  }
}

struct ClipboardItem {
  format @0 :Text;

  # Its bytes, in the message; or, where the call carries a pageset, `size` bytes from `offset`
  # in it, and `data` is empty.
  data @1 :Data;
  offset @2 :UInt64;
  size @3 :UInt64;
}

# What becomes of a copy beside being what the clipboard holds. See Window.writeClipboard and
# window::ClipboardKeep.
enum ClipboardKeep {
  # It joins the clipboard's history.
  history @0;

  # It replaces the newest entry of the history, where the same program wrote that and the
  # clipboard still holds it, rather than adding another: a kill appended to the last.
  amend @1;

  # It joins no history, and is gone once replaced.
  current @2;

  # A secret, such as a password: as `current`, shown nowhere, and cleared when the session locks.
  secret @3;
}

# A file or folder a drag hands to the program whose window it is dropped on (Window.drag).
struct DraggedFile {
  # An absolute path without `.` or `..`.
  path @0 :Text;

  # Whether the program it is dropped on may change it, where the dragging program may.
  write @1 :Bool;
}

# One of a window's commands, as Window.setCommands gives it: what a person can ask the window to
# do, which the launcher finds and the guide to the keys lists. See library/ui/commands.md.
struct WindowCommand {
  # Names it to Compositor.runCommand: unique among the window's commands, at most
  # window::kMaximumCommandId bytes of lower-case letters, digits and hyphens.
  id @0 :Text;

  # As a menu shows it, and the other words a search finds it by. UTF-8, each at most
  # window::kMaximumCommandText bytes, the title not empty, and at most window::kMaximumKeywords
  # keywords.
  title @1 :Text;
  keywords @2 :List(Text);

  # The keys that run it, written as library/ui/commands.md writes them ("Ctrl+Shift+S"), or empty
  # for none. Shown only: the window answers its keys itself.
  keys @3 :Text;

  # Whether it can run now. A disabled command is listed, but runCommand refuses it.
  enabled @4 :Bool;

  # Whether it turns something on and off, and if so whether that is on.
  toggle @5 :Bool;
  checked @6 :Bool;

  # Whether the launcher asks for a second Enter when a search found it.
  destructive @7 :Bool;

  # The submenu of the window's menu it is in, empty for none, a separator before it, and whether
  # a toggle is one of a set of which one is on; see library/ui/commands.md#menus. The menu's
  # name is checked as the title is, though it may be empty.
  menu @8 :Text;
  separated @9 :Bool;
  radio @10 :Bool;
}

# One of the compositor's own keys, as Compositor.desktopKeys lists them for the guide to the keys:
# the keys, written as library/ui/commands.md writes a chord ("Super+Ctrl+Left"), or with "1–9"
# or "Arrows" for a key that stands for several, and what they do.
struct DesktopKey {
  keys @0 :Text;
  title @1 :Text;
}

# What kind of window Compositor.windows lists.
enum WindowKind {
  # A tiled or floating application window.
  window @0;
  # A window's dialog (Window.dialog), whose owner is the window.
  dialog @1;
  panel @2;
  # An anchored popup (Window.popup) or a window's menu (Window.menu), whose owner is the window it
  # hangs from.
  popup @3;
  menu @4;
  # A HUD surface of the panel (Window.hud).
  hud @5;
  # An overlay the desktop placed itself.
  overlay @6;
}

# A window as Compositor.windows lists it.
struct WindowListing {
  # As Compositor.automate names it.
  identifier @0 :UInt32;
  kind @1 :WindowKind;

  # The window a dialog, popup or menu belongs to, or the panel for a HUD surface; zero for none.
  owner @2 :UInt32;

  # The Loader's name for its program, and its caption's title, empty for a window with none.
  application @3 :Text;
  title @4 :Text;

  # Whether it offers its controls (Window.automation), so automate can reach them.
  automatable @5 :Bool;

  # Whether it has keyboard focus, whether it is the current window (Compositor.current), and
  # whether it is on screen rather than a tab behind another, in a workspace not shown or a hidden
  # popup.
  focused @6 :Bool;
  current @7 :Bool;
  shown @8 :Bool;

  # The workspace holding it, as Compositor.workspaces lists it, or zero for the panel, a popup or
  # an overlay; and whether that is the caller's own (Compositor.lendWorkspace).
  workspace @9 :UInt32;
  aside @10 :Bool;
}

# A workspace as Compositor.workspaces lists it.
struct WorkspaceInfo {
  # Stays with the workspace for its life, unlike its position, which changes as others are made
  # and deleted. Every other workspace call names one by this.
  identifier @0 :UInt32;
  name @1 :Text;

  # How many windows it holds, not counting dialogs, which are with the windows they belong to.
  windows @2 :UInt32;

  # The output it is on, by the identifier display/0 gives the output (drivers/display.capnp), and
  # whether that output shows it. Each output shows one of its workspaces; see services/windows.md,
  # Workspaces.
  output @3 :UInt32;
  displayed @4 :Bool;
}

# A pointer the compositor reads, as Pointer.describe gives it. See Compositor.pointers.
struct PointerUse {
  # What system.mouse.devices keeps its settings by, the same for every device of its model.
  identity @0 :Text;
  name @1 :Text;
  kind @2 :Pointers.PointerKind;
  wheel @3 :Bool;
}

# One output of display/0, as the compositor uses it. See Compositor.outputs.
struct OutputUse {
  # display/0's identifier for it and its connector's name, as Display.outputs gives them, and
  # whether its display is part of the machine, as a laptop's panel is.
  identifier @0 :UInt32;
  connector @1 :Text;
  builtIn @2 :Bool;

  # The display's identity, which the compositor's records of the sets of displays name it by:
  # its EDID's manufacturer, product and serial number, with "@" and the connector's name where
  # the EDID gives no serial number. See services/windows.md, Workspaces.
  identity @3 :Text;

  # Whether it shows workspaces: lit, and for the built-in display, its lid open or no other
  # display in use. Then where it is in the logical units every output shares, and its logical
  # size; otherwise all zero.
  inUse @4 :Bool;
  x @5 :UInt32;
  y @6 :UInt32;
  width @7 :UInt32;
  height @8 :UInt32;

  # How many of its pixels make a logical unit, in 120ths, which its windows are configured with:
  # its own (system.display.displays), or else what its EDID's size gives, or else what its pixels
  # give. See services/windows.md, Coordinates and scaling.
  scale @9 :UInt32;

  # The name its EDID gives the display, such as "DELL U2515H", or empty where it gives none, and
  # while it is in use, its size in pixels and its refresh rate, which are its mode's; otherwise
  # zero.
  name @10 :Text;
  pixelWidth @11 :UInt32;
  pixelHeight @12 :UInt32;
  refreshMillihertz @13 :UInt32;

  # The modes its display offers, its preferred first, which system.display.displays chooses
  # among.
  modes @14 :List(DisplayMode);

  # How its display shows color, as the compositor takes it.
  color @15 :DisplayColor;

  # The picture's size its EDID gives, in millimeters, zero where it gives none, as a projector's
  # does not, and for a window on a host, whose EDID describes no display; and while it is in use,
  # the scales offered it at its mode, smallest first, in 120ths.
  # See services/windows.md, Coordinates and scaling.
  widthMillimeters @16 :UInt32;
  heightMillimeters @17 :UInt32;
  scales @18 :List(UInt32);

  # Its HDR, which system.display.displays turns on and sets the white of. See services/color.md,
  # HDR displays.
  hdr @19 :OutputHdr;

  # The slowest refresh rate its mode offers with variable refresh, zero where it offers none and
  # while it is not in use, and whether it is lit with it, which system.display.displays turns off.
  slowestRefreshMillihertz @20 :UInt32;
  variableRefresh @21 :Bool;

  # What its panel has to leave clear for the camera in its display, in logical units across the
  # output: where that begins and how wide it is. Zero where there is none beside the panel.
  cameraLeft @22 :UInt32;
  cameraWidth @23 :UInt32;
}

# An output's HDR: whether its display offers it at its mode, and whether it is lit in it; then what
# it shows ordinary white at and the brightest it is sent, in cd/m², as they would be where it is not
# lit in it. Both zero where it does not offer it, and for a built-in panel that shows HDR by raising
# its backlight, whose white follows its brightness.
struct OutputHdr {
  offered @0 :Bool;
  on @1 :Bool;
  white @2 :Float32;
  peak @3 :Float32;
}

# What a display is taken to show: where that came from, the standard space it is or its own
# primaries, and how much of two standard spaces' gamuts it covers. See
# services/color.md, Characterizing a display, and <display/color.h>.
struct DisplayColor {
  source @0 :Source;
  enum Source {
    # Nothing describes the display: sRGB.
    nothing @0;
    # A window on a host, whose EDID describes no display: sRGB.
    emulated @1;
    # A standard space chosen for it in system.display.displays.
    chosen @2;
    # Its EDID says it shows sRGB by default.
    edidSrgb @3;
    # Its EDID's primaries and white are within 0.03 of sRGB's: sRGB.
    edidNearSrgb @4;
    # Its EDID's primaries describe no display: sRGB.
    edidUnusable @5;
    # Its EDID's own primaries.
    edid @6;
    # A profile chosen for it in system.display.displays.
    profile @7;
  }

  # The standard space it is taken as, or custom where it is its EDID's own primaries or a
  # profile's, whose chromaticities are its matrix's adapted back to D65.
  space @1 :ColorPrimaries;
  chromaticities @2 :Chromaticities;

  # How much of sRGB's and Display P3's gamuts it covers, in thousandths, by area in the CIE 1976
  # u'v' diagram.
  srgbCoverage @3 :UInt16;
  displayP3Coverage @4 :UInt16;
}

# Standard spaces' primaries, each with D65's white.
enum ColorPrimaries {
  srgb @0;
  displayP3 @1;
  adobeRgb @2;
  bt2020 @3;
  custom @4;
}

# A point in the CIE 1931 xy chromaticity diagram.
struct Chromaticity {
  x @0 :Float32;
  y @1 :Float32;
}

# A color space's primaries and white point.
struct Chromaticities {
  red @0 :Chromaticity;
  green @1 :Chromaticity;
  blue @2 :Chromaticity;
  white @3 :Chromaticity;
}

# What a window's pixels are (Window.setColor, and what `configure` prefers).
struct ColorDescription {
  union {
    # The window's configuration's preferred description: its output's composition space, for the
    # configuration the commit names.
    preferred @0 :Void;

    described :group {
      primaries :union {
        # A standard space's, other than custom.
        named @1 :ColorPrimaries;
        custom @2 :Chromaticities;
        # Those of the preferred description, for the output the window is on as it is drawn.
        preferred @10 :Void;
      }
      transfer :union {
        srgb @3 :Void;
        linear @4 :Void;
        gamma22 @5 :Void;
        # BT.1886's, a gamma of 2.4.
        bt1886 @6 :Void;
        # skcms's seven parameters, g, a, b, c, d, e and f: (ax + b)^g + e above d, cx + f below.
        parametric @7 :List(Float32);
        # HDR's: SMPTE ST 2084's, PQ, and ITU-R BT.2100's hybrid log-gamma with its display's
        # system gamma.
        pq @8 :Luminances;
        hlg @9 :Luminances;
        # sRGB's curve carried on past white to this many times it, all divided by one number so
        # that the brightest is one: what an output showing HDR composes in. From 1 to 125. What is
        # up to white is shown at its own light wherever the window is, and what is brighter rolled
        # off to what the output gets.
        extendedSrgb @11 :Float32;
      }
    }
  }
}

# How bright HDR pixels are meant to be, in cd/m². Zero for what the content does not say.
struct Luminances {
  # What the content shows its diffuse white at, 203 where it does not say. The display shows it as
  # white.
  referenceWhite @0 :Float32;
  # The brightest the content holds, and for HLG the peak of the display it is graded for, 1000
  # where it does not say.
  peak @1 :Float32;
}

# A mode a display offers: its size in pixels and its refresh rate, and whether its color is sent
# subsampled, with less detail than its brightness, since the link would not carry it whole, and
# whether it offers HDR (see OutputMode in drivers/display.capnp).
struct DisplayMode {
  width @0 :UInt32;
  height @1 :UInt32;
  refreshMillihertz @2 :UInt32;
  subsampled @3 :Bool;
  hdr @4 :Bool;
}

# Where the panel shows a workspace: a rectangle of its content, in logical units. See
# Window.setWorkspaceTargets.
struct WorkspaceTarget {
  # The workspace's identifier, as Compositor.workspaces lists it.
  workspace @0 :UInt32;
  x @1 :UInt32;
  y @2 :UInt32;
  width @3 :UInt32;
  height @4 :UInt32;
}

# A window's status, as Compositor.statuses lists it.
struct WindowStatus {
  # As Compositor.current names it, the Loader's name for its program, and its caption's title.
  window @0 :UInt32;
  application @1 :Text;
  title @2 :Text;

  # The workspace it is in, by the identifier Compositor.workspaces gives, and whether it is on
  # screen.
  workspace @3 :UInt32;
  shown @4 :Bool;

  # Names this status to Compositor.showStatus. It changes with the status, but for how far along a
  # working one is and what it says it is doing.
  serial @5 :UInt64;

  # When it began, in microseconds on the monotonic clock: when it last changed as `serial` does.
  since @6 :UInt64;

  # As it is shown, which for a time-critical one of a program that may not interrupt is `waiting`.
  status @7 :Statuses.StatusRecord;
}

# Why a window is asleep: shown in its place without its program. See services/restore.md.
enum SleepReason {
  # The computer restarted, or was shut down, while it was open.
  restarted @0;

  # Its program crashed.
  crashed @1;
}

# A window asleep, as Compositor.asleep lists it.
struct SleepingWindow {
  # As Compositor.current names it, what it is for, as WindowListing.application, and its title.
  window @0 :UInt32;
  application @1 :Text;
  title @2 :Text;

  # Names it to Open.restore, beside its application, for as long as it is asleep: the id of its
  # restore record, or one of the compositor's own for a window with none, which `recorded` says.
  id @3 :Text;
  recorded @4 :Bool;

  why @5 :SleepReason;

  # Whether its program starts only once a person asks for it, rather than as the window is shown.
  waits @6 :Bool;

  # Whether it is on screen, with the session unlocked.
  shown @7 :Bool;

  # For one whose program crashed, the crash, as CrashReporter.recent identifies it.
  crash @8 :UInt64;
}

# Owns the display and decides what is on screen. See services/windows.md.
#
# A program's manifest gives it `windows` to make windows, and `windows:desktop` for what only the
# desktop does to the whole session: making the panel or an overlay with createWindow, closeAll,
# setBrightness and changing workspaces. Without it those fail with kAccessDenied.
# `windows:displays` is what arranges the displays (placeOutput), as Settings does. `windows:trusted`
# is what makes a trusted window and waits for a person to be at another (attend), which only the
# Policy service is given, and `windows:automate` what lists the windows and reaches their controls
# (windows and automate). `windows:activate`, which the Open service, VmManager and the Shell are
# given, lets a program bring one of its windows forward (allowActivation). `windows:screenshots`,
# which only the Shell is given, reads what the screen shows (screenshot). `windows:crashes`, which
# only the crash reporter is given, says that a program crashed (programCrashed). `windows:insert`,
# which only the Shell is given, types into another program's window
# (insertText). Who a caller is comes from its connection (Provider.connect), never from a message.
interface Compositor {
  # Creates a window: one program's rectangle of the screen. It exists from this call and becomes
  # visible at its first commit; there is no map call, since an empty window has nothing to show.
  #
  # Each window is its own channel, so closing the channel destroys the window and a program can
  # have several. The title is written in the caption of the frame the compositor draws; the client
  # never sees that frame.
  #
  # `role` selects the kind of window. kAccessDenied for a panel or an overlay without
  # `windows:desktop`, or a trusted window without `windows:trusted`; kNoMemory for a second panel
  # on one output, or an overlay past the limit; and kBusy for a second trusted window. A panel is
  # for the output `output` names, by the identifier Compositor.outputs gives it, and is shown while
  # that output is in use; `output` means nothing for any other role.
  #
  # The window's buffers are charged to the connection's payer (Provider.connect), the program that
  # opened `windows`: the compositor makes the buffers and passes their charge on (see
  # pagesetCharge), so the program drawing them is the one a page limit or the out-of-memory killer
  # counts them against. Its dialogs and popups are charged to the same process.
  #
  # `presentation` asks how a tiled window opens; see Presentation. kInvalid for the panel or an
  # overlay asking for anything but normal, and kIllegalSequence for a title that is not UTF-8.
  #
  # `placement` opens a tiled window where a drag of this program that carried a window was
  # released (InputEvent.placement), as dropping a window's caption there would put it, in place of
  # `presentation`. A placement is used once, by the program whose drag left it, within
  # window::kPlacementMicroseconds of the release; one that is not, or that names a workspace since
  # deleted, is ignored, and the window opens as any other. See services/windows.md, Carrying a
  # window.
  #
  # `entry`, when not empty, is the id of a launch entry the program keeps for itself
  # (services/open.md#kept-entries), such as a browser's for the web application the window shows:
  # the window is then for that entry, with its name, icon and place to go back to, rather than for
  # the program, wherever the program's own windows are (services/windows.md, Where windows go back
  # to). One the program does not keep is the program's window, which goes back where others of that
  # name were. It changes nothing the window may do.
  #
  # `restore`, when not empty, is the id of a window of this program's that is asleep, as the program
  # was opened to come back to it (Opening.restore in services/open/open.capnp): the window takes its
  # place, as the same window, keeping its size, tab, workspace and focus whatever `presentation` and
  # `placement` ask. Ignored where the program has no such window asleep. See services/restore.md.
  createWindow @0 (title :Text, role :WindowRole = tiled, presentation :Presentation = normal,
                   output :UInt32 = 0, placement :UInt32 = 0, entry :Text, restore :Text)
      -> (window :UInt32 $Rpc.handle(channel) $Rpc.speaks("Window"));

  # Asks every window to close and returns how many were asked.
  #
  # The same advisory close as the frame's button, sent to all windows with InputEvent.stopping set:
  # a client that refuses keeps its window, and the count says nothing about the outcome. The caller
  # handles refusals; see services/power.md.
  #
  # Provided here because window channels belong to their clients, so nothing else could send this.
  closeAll @1 () -> (windows :UInt32);

  # One output's recent composition passes after `since`, oldest first, from a record of its last
  # 1024. Passes older than that are gone, which a gap in the sequence shows. Each output numbers
  # its own. `output` is an identifier Compositor.outputs gives, and the default, which no output
  # has, means the primary output, which redraw draws. kNotFound for an output the compositor has
  # not composed onto.
  passes @2 (since :UInt64, output :UInt32 = 4294967295) -> (passes :List(CompositionPass));

  # Redraws the whole of the primary output, the panel's, and answers once the pass that drew it
  # has presented it. For measuring a full-screen pass; see services/windows.md, Measuring
  # composition.
  redraw @3 () -> ();

  # The display's brightness as a percentage, 0 to 100, the dimmest the panel stays lit at to its
  # brightest. The compositor owns it: it applies system.display.brightness, steps it for the
  # brightness keys, and saves key and RPC changes. It also follows changes saved by Settings.
  #
  # Answers at once when `since` differs from the current generation, and otherwise waits for a
  # change, as Output.watch does, so passing back the generation answered last follows the
  # brightness. Generations start at 1, so 0 reads the current one. kNoCall when the display has
  # no backlight the compositor can set; the first call after startup can wait for the compositor
  # to learn which.
  brightness @4 (since :UInt32) -> (percent :Float64, generation :UInt32);

  # Sets the brightness, shown at once and saved to system.display.brightness a second after the
  # last change. Out-of-range values are clamped. kNoCall like brightness, and kInvalid for a
  # value that is not a number.
  setBrightness @5 (percent :Float64) -> ();

  # The workspaces in order, and the identifier of the one the current output shows. Answers at
  # once when `since` differs from the current generation, and otherwise waits for a change to the
  # names, the order, the outputs, which are shown or how many windows one holds, as brightness
  # does. Generations start at 1, so 0 reads the current list. See services/windows.md, Workspaces.
  workspaces @6 (since :UInt32)
      -> (workspaces :List(WorkspaceInfo), shown :UInt32, generation :UInt32);

  # Shows a workspace. kNotFound for an identifier no workspace has.
  showWorkspace @7 (workspace :UInt32) -> ();

  # Makes a workspace after the last and shows it. An empty name means "Workspace" and the lowest
  # number no other workspace's name has. kInvalid for a name over 64 bytes, and kNoMemory once
  # there are 32 workspaces.
  createWorkspace @8 (name :Text) -> (workspace :UInt32);

  # kNotFound for an unknown workspace, and kInvalid for an empty name or one over 64 bytes.
  renameWorkspace @9 (workspace :UInt32, name :Text) -> ();

  # Deletes a workspace. Its windows join the workspace before it, or after it for the first, and
  # that one is shown if it was. kNotFound for an unknown workspace, and kInvalid for the only one.
  deleteWorkspace @10 (workspace :UInt32) -> ();

  # Forgets where applications' windows go back to in a workspace, whether they float there, and
  # its collapsed stacks. Its windows stay where they are. kNotFound for an unknown workspace. See
  # services/windows.md, Where windows go back to.
  resetWorkspace @11 (workspace :UInt32) -> ();

  # How long it has been since the last keyboard or pointer input, a brightness key, the machine
  # waking or a display hold ending (holdDisplay), in microseconds; counted from the compositor's
  # start before any. The monotonic clock it
  # is measured on does not count time asleep. The Power service suspends the machine by it; see
  # services/power.md, Sleeping when idle.
  idle @12 () -> (microseconds :UInt64);

  # The current window: the one with keyboard focus, or the window a focused dialog belongs to, and
  # while the panel or an overlay has focus, the window that had it before, for as long as it is
  # shown. `window` is zero, and the rest empty, when there is none. `title` is its caption's and
  # `application` the Loader's name for its program, as services/windows.md identifies one.
  # `output` is the output it is on, by Compositor.outputs' identifier, or with no window the
  # current output, whose panel shows it. Answers and waits as brightness does, a change being
  # another window becoming current, its title changing, or its moving to another output.
  # kAccessDenied without `windows:desktop`. See services/windows.md, The current window.
  current @13 (since :UInt32)
      -> (window :UInt32, title :Text, application :Text, generation :UInt32, output :UInt32);

  # Asks the current window for its menu, as Super+M does, focusing it first, and places the menu
  # below the panel with its left edge at `left`, a length `width` of the panel's content being
  # what it hangs from, in the panel's logical units. A press on the panel that took focus from that
  # window's menu makes the next call do nothing, so a panel control that opens the menu also closes
  # it. kNotFound without a panel or a current window, and kAccessDenied without
  # `windows:desktop`. See services/windows.md, Window menus.
  currentMenu @14 (left :Int32, width :UInt32) -> ();

  # The current window's commands, as it last gave them with Window.setCommands, in its order, with
  # the window as `current` names it; none while there is no current window or it gave none.
  # Answers at once. kAccessDenied without `windows:desktop`. See services/windows.md, Window
  # commands.
  currentCommands @15 () -> (window :UInt32, application :Text, commands :List(WindowCommand));

  # Asks `window` to run its command `id`, sending it `command` on its input queue, as its own keys
  # would run it. `window` has to be the current window still, and to have given an enabled command
  # with that id: kNotFound when it is not current or has no such command, and kInvalid for one it
  # gave as disabled. kAccessDenied without `windows:desktop`. See services/windows.md, Window
  # commands.
  runCommand @16 (window :UInt32, id :Text) -> ();

  # The compositor's own keys, the Super keys services/windows.md lists, one entry for keys that do
  # the same to different places, in the order the guide to the keys shows them. They do not
  # change while the compositor runs. kAccessDenied without `windows:desktop`.
  desktopKeys @17 () -> (keys :List(DesktopKey));

  # Every window but the trusted window, tooltips and a drag's icon, in the order they were made.
  # Answers at once when `since` differs from the current generation, and otherwise waits for a
  # change to what it lists, as brightness does. kAccessDenied without `windows:automate`. See
  # services/windows.md, Automation.
  windows @18 (since :UInt32) -> (windows :List(WindowListing), generation :UInt32);

  # A channel to `window`'s controls, on which it serves Automation (library/automation/
  # automation.capnp). Answers at once; the window is handed the other end at its next
  # Window.automation, and calls on this one wait until it takes it. kNotFound for an identifier
  # no listed window has, kNoCall for a window that does not offer its controls, kBusy while
  # window::kMaximumAutomationWaiting channels are waiting for the window to take them, and
  # kAccessDenied without `windows:automate`. See services/windows.md, Automation.
  automate @19 (window :UInt32)
      -> (automation :UInt32 $Rpc.handle(channel) $Rpc.speaks("Automation"));

  # Highlights a rectangle of `window`'s content, in its logical units, as an inspector shows where
  # a control is: the selection color, a quarter opaque, inside a two-unit rule of it, clipped to
  # the window's content and drawn over every window and under the cursor, while the window is on
  # screen, following it as it moves. One at a time: a highlight replaces any other. An empty
  # rectangle takes it away, as the window going or the caller's connection closing do. kNotFound
  # for a window windows does not list, and kAccessDenied without `windows:automate`. See
  # services/windows.md, Automation.
  highlight @20 (window :UInt32, x :UInt32, y :UInt32, width :UInt32, height :UInt32) -> ();

  # The outputs the compositor has composed onto, lit or not, in the order it first did, and a
  # generation that changes with any of what they report. Answers at once when `since` differs
  # from the current generation, and otherwise waits for a change, as workspaces does.
  outputs @21 (since :UInt32) -> (outputs :List(OutputUse), generation :UInt32);

  # Moves a workspace to the output `output` names, by the identifier Compositor.outputs gives it,
  # keeping its place in the order, as Super+Alt and an arrow moves the one shown: one shown is shown
  # there, that output becomes current and the focus follows it, and one alone on its output
  # changes places with the one the other shows. A workspace not shown waits on the other output.
  # Moving one to the output it is on changes nothing. kNotFound for an unknown workspace or an
  # output not in use, and kAccessDenied without `windows:desktop`. See services/windows.md,
  # Workspaces.
  moveWorkspace @22 (workspace :UInt32, output :UInt32) -> ();

  # Places an output in use with its top left corner at (x, y) in the logical units every output
  # shares, as a person arranges the displays: moved the least it takes to touch another along an
  # edge without overlapping any, lined up with a neighbor's edges or middle within a few units, the
  # others staying where they are; then every output moves together so the least x and y are zero.
  # Compositor.outputs then reports where each went. The record of the set of displays connected
  # keeps it, so the same displays connected again sit as they did. kNotFound for an output not in
  # use, and kAccessDenied without `windows:displays` or `windows:desktop`. See
  # services/windows.md, Workspaces.
  placeOutput @23 (output :UInt32, x :Int32, y :Int32) -> ();

  # Lets the program `session`, as the Loader names it (Provider.connect), bring one of its windows
  # forward, once, within the next ten seconds: with Window.activate, or by opening a window, which
  # then takes the focus. The Open service asks as it opens a program, or gives a running single
  # instance an opening (services/open.md#single-instances), for `asker`, the program that asked it
  # to, or zero for the caller itself, as the Shell asks when a person chooses an action of an
  # application's item on the bar. A window of `session`'s that opened without the focus within
  # the ten seconds before comes forward at once instead. Allowing it again replaces what it was
  # allowed. kAccessDenied without `windows:activate`, and kNotReady for an `asker` a person is not
  # using: one that neither has the focus nor had it within the ten seconds, which allows nothing.
  #
  # With `behind`, `session` is not to come forward, and nothing is allowed. Then, and for an
  # `asker` without the focus whose window a borrower shows (useWindow), what `session` opens
  # without the focus within the ten seconds before or after goes to the borrower's workspace
  # (lendWorkspace), `asker` being the borrower or that window's program; kNotReady with `behind`
  # where there is none.
  #
  # With `tab`, the window `session` opens by this is the last tab of the stack of the window with
  # the focus, where that is a tiled window of `asker`'s, rather than going where a new window does.
  # See services/windows.md, Activation.
  allowActivation @24 (session :UInt64, asker :UInt64, behind :Bool, tab :Bool) -> ();

  # Locks the session, as Super+L does: every window but the lock screen's (WindowRole.lock) is
  # hidden from every output, which shows its wallpaper, and the pointer and keyboard reach nothing
  # else; the compositor's shortcuts do nothing. It stays locked, whether or not a lock screen is
  # open, until unlock is asked. kAccessDenied without `windows:lock`. See services/windows.md,
  # The locked session.
  lock @25 () -> ();
  unlock @26 () -> ();

  # Whether the session is locked, answered at once when `since` is not the current generation and
  # otherwise when it changes, as brightness answers. kAccessDenied without `windows:lock` or
  # `windows:desktop`.
  locked @27 (since :UInt32) -> (locked :Bool, generation :UInt32);

  # Takes over drawing a dialog another program made of one of its windows (Window.dialog), as the
  # Open service draws the file dialogs programs ask it for (services/open.md#the-powerbox), or a
  # tiled window it made (createWindow), as a program with no window for a dialog does.
  # `dialog` is the channel that call gave, which that program handed the caller, and is
  # consumed. The answer is a new channel to the dialog, which from then on is the one it ends with.
  # Every other channel to it closes, the one handed over and any Window.connect made, and so do
  # the dialogs, popups and menus opened through them, so the program that made it can no longer
  # draw it, read its input or lay anything over it. It stays that program's dialog in every other
  # way: modal to its window, charged to it, and named and placed with it. What it puts on the
  # clipboard, what it drags and what is dropped on it are the caller's from then on, as are those
  # of the dialogs, popups and menus opened through it. See services/windows.md, Dialogs drawn by
  # another program.
  #
  # kInvalid for a channel that is not the window's own as Window.dialog or createWindow gave it:
  # one leading to no window, to a window of another kind, or a Window.connect channel; kBusy for
  # one taken over already, and kNoMemory when the new channel cannot be made.
  adopt @28 (dialog :UInt32 $Rpc.handle(channel) $Rpc.speaks("Window"))
      -> (window :UInt32 $Rpc.handle(channel) $Rpc.speaks("Window"));

  # The mice, pointing sticks and tablets the compositor reads, each identity once, in the order it
  # found them, and a generation that changes as one comes or goes. Answers at once when `since`
  # differs from the current generation, and otherwise waits for a change, as outputs does.
  # Settings shows them on its Mouse page. See services/windows.md, Mouse and touchpad settings.
  pointers @29 (since :UInt32) -> (pointers :List(PointerUse), generation :UInt32);

  # The programs holding the screen lit (Power.hold with `display`), by their Loader sessions,
  # replacing those the last call named. While one of them shows a window the screen does not go
  # dark when idle; once none does, the countdown starts over. The Power service calls it whenever
  # its holds change. kAccessDenied without `windows:desktop`. See services/windows.md, Display
  # blanking.
  holdDisplay @30 (sessions :List(UInt64)) -> ();

  # Which of the programs holdDisplay named show a window, answered at once when `seen` is not the
  # current count, and otherwise once that changes. A window shows while it is on screen: in a
  # workspace a display in use shows, not behind a fullscreen window, and not while the session is
  # locked. kAccessDenied without `windows:desktop`.
  displayHolders @31 (seen :UInt64) -> (count :UInt64, showing :List(UInt64));

  # The clipboard's history (services/windows.md, Clipboard history): what was copied, newest
  # first, pinned entries among the rest, each with its summary, how it was copied and whether it
  # is the one the clipboard holds; with a generation, answered at once when `since` differs from
  # it and otherwise once it changes, as pointers is; and the time now, as entries give it, in
  # seconds since the epoch. A secret shows nothing but that it is one and who copied it.
  # kAccessDenied, as for every call below, without `windows:clipboard`.
  clipboardHistory @32 (since :UInt64)
      -> (entries :List(ClipboardEntry), generation :UInt64, now :Int64);

  # Makes an entry what the clipboard holds, the newest, and with `paste` sends a `paste` request
  # to the window that was current when it was asked, once that has the focus again, as Super+V
  # would, within a second, and to no other. kNotFound for an entry not held, and kNotReady for a
  # pinned one whose bytes could not be read back.
  useClipboardEntry @33 (entry :UInt64, paste :Bool) -> ();

  # Pins an entry or unpins it. kInvalid for a secret, one copied to join no history, or one past
  # the history's largest entry; kOutOfBounds past the pinned entries' bounds; kNotFound for an entry
  # not held.
  pinClipboardEntry @34 (entry :UInt64, pinned :Bool) -> ();

  # Forgets an entry, pinned or not; forgetting the one the clipboard holds clears the clipboard.
  # kNotFound for one not held.
  removeClipboardEntry @35 (entry :UInt64) -> ();

  # Forgets every entry but the pinned ones and the one the clipboard holds.
  clearClipboardHistory @36 () -> ();

  # What the compositor holds in GPU memory, for measuring it; see services/windows.md, GPU memory.
  memory @37 () -> (memory :CompositorMemory);

  # A picture of what the screen shows, without the cursor, as `subject` says. The pixels are
  # `pages`, `height` rows of `stride` bytes, each pixel as argb8888 has it: every one opaque but in
  # a picture of a window, which is clear where neither it nor what it opened is. They are in the
  # space `color` describes, and charged to the connection's payer as a window's buffers are.
  #
  # Answers at once, except that `selection` waits for a person to draw a rectangle, and fails with
  # kInterrupted if they do not. kNotReady while the session is locked, a trusted window is open, the
  # output is dark, or, for a selection, a button is held; kBusy for a selection while another is
  # being drawn; kNotFound for `window` with no window shown; kNoMemory when the picture cannot be
  # held; kUnexpected when the GPU could not draw it; and kAccessDenied without
  # `windows:screenshots`. See services/windows.md, Screenshots.
  screenshot @38 (subject :ScreenshotSubject)
      -> (pages :UInt32 $Rpc.handle(pageset), width :UInt32, height :UInt32, stride :UInt32,
          color :ColorDescription);

  # Puts an item of the caller's on the desktop's bar, which it serves as BarItem on the other end
  # of `item` (library/bar/README.md), until that channel closes. The desktop takes it with
  # nextBarItem. `entry` is the id of a launch entry the application keeps that the item is for, as
  # createWindow's is, or empty. kOutOfBounds while 16 items wait for the desktop to take them, and
  # kAccessDenied without `windows:bar`. See library/bar/README.md#items-of-applications.
  addBarItem @39 (item :UInt32 $Rpc.handle(channel) $Rpc.speaks("BarItem"), entry :Text) -> ();

  # The next item an application put on the bar, waiting until there is one: the application as the
  # Loader names it (services/windows.md), the channel to follow it on, and the session of the program
  # that put it there, for allowActivation when a person chooses something of the item's. One call
  # waits at a time; another fails with kNotReady. kAccessDenied without `windows:desktop`.
  # `interrupts` says whether it was given `windows:interrupt`.
  nextBarItem @40 ()
      -> (application :Text, item :UInt32 $Rpc.handle(channel) $Rpc.speaks("BarItem"),
          session :UInt64, interrupts :Bool);

  # Says whether the caller has something to play and whether it plays now, so the keyboard's media
  # keys reach it: until it says otherwise or this connection closes. A program that plays several
  # things a person controls apart opens a connection for each. The keys go to the program with the
  # focus, if it has something to play, and otherwise to the one that started playing last, so a
  # program says `playing` as it starts and `paused` while it could go on. kInvalid for a playback
  # not listed. See services/windows.md#media-keys.
  setPlayback @41 (playback :MediaPlayback) -> ();

  # The next media key meant for what this connection plays, waiting until there is one. The caller
  # does what it can of it and ignores the rest. At most 16 keys wait to be asked for, after which
  # more are dropped. One call waits at a time on a connection; another fails with kNotReady.
  mediaKey @42 () -> (key :MediaKey);

  # Pauses everything that plays, as headphones disconnecting does: each player that said it plays
  # is given its play/pause key. kAccessDenied without `windows:media`.
  pausePlayback @43 () -> ();

  # A button pressed on a remote control of the person's, such as headphones. Play goes, when
  # nothing plays, to the player a media key would, and pause to everything that plays; the rest go
  # where the media keys do. kAccessDenied without `windows:media`.
  pressRemote @44 (button :RemoteButton) -> ();

  # Whether anything that takes the media keys plays, which a remote control may show. Generations
  # start at 1 and move when that changes; 0 reads now, and a matching generation waits for a
  # change. kAccessDenied without `windows:media`.
  playing @45 (since :UInt32) -> (playing :Bool, generation :UInt32);

  # Every window with a status, in the order the windows were made. Answers at once when `since`
  # differs from the current generation, and otherwise waits for a change to what it lists, as
  # brightness does. kAccessDenied without `windows:desktop`. See services/status.md.
  statuses @46 (since :UInt32) -> (statuses :List(WindowStatus), generation :UInt32);

  # Does what a person chose to do with a window's status: brings the window forward and sends it
  # `statusChosen`; presses the button `action` names of its time-critical status, sending it
  # `statusAction`, which takes nothing away, since the program says what follows; or dismisses its
  # time-critical status. kNotFound for a window with no status, and except for `show`, for one
  # whose status is no longer the one `serial` names or has no such button. kAccessDenied without
  # `windows:desktop`.
  showStatus @47 (window :UInt32, serial :UInt64, answer :StatusAnswer, action :Text) -> ();

  # Lights the screen if it is dark, and starts its countdown over, as a key pressed would. A closed
  # lid keeps it dark. For what interrupts a person. kAccessDenied without `windows:desktop`.
  light @48 () -> ();

  # The windows that are asleep, in the order they were made, answered at once when `since` differs
  # from the current generation, and otherwise once what it lists changes, as brightness does. The
  # Shell opens the program of each that is shown and does not wait (Open.restore), and draws what
  # each shown one says meanwhile. kAccessDenied without `windows:desktop`. See services/restore.md.
  asleep @49 (since :UInt32) -> (windows :List(SleepingWindow), generation :UInt32);

  # A channel to draw the sleeping window `window` with and read its input, which goes on until its
  # program takes its place, when it is asked to close and what it draws no longer shows. Until
  # something is drawn, its content is blank.
  # It can open no dialog, popup or menu. kNotFound for a window that is not asleep, kBusy while
  # another channel draws it, and kAccessDenied without `windows:desktop`.
  drawAsleep @50 (window :UInt32)
      -> (channel :UInt32 $Rpc.handle(channel) $Rpc.speaks("Window"));

  # Closes a sleeping window, as its frame's close button does, forgetting its restore record.
  # kNotFound for a window that is not asleep, and kAccessDenied without `windows:desktop`.
  closeAsleep @51 (window :UInt32) -> ();

  # Says that the program `session` crashed, as the Loader names it (Provider.connect), before its
  # process ends: each of its windows that would come back after a restart falls asleep where it is,
  # saying `crash`, and its others close. One that was on screen, that has no restore record, or whose
  # program came back to it less than a minute ago waits for a person. Nothing happens for a program
  # with no windows. kAccessDenied without `windows:crashes`. See services/restore.md.
  programCrashed @52 (session :UInt64, crash :UInt64) -> ();

  # Waits until a person is at the window a program runs in, for what has something to ask them for it:
  # that of the first of `programs` with one, sessions as the Loader names them, or with none, one of
  # the application's `application` names. Until then the window's status is `waiting` with `line`, in
  # place of what its program says. Answered with `window` true once the window has the focus, or a
  # dialog or popup of its, at once if it does; and with false at once where there is no such window,
  # or as it closes. The caller's connection closing withdraws it. kAccessDenied without
  # `windows:trusted`. See services/status.md#what-the-desktop-asks.
  attend @53 (programs :List(UInt64), application :Text, line :Text) -> (window :Bool);

  # Lends the caller a workspace named `name`, for windows it shows a person itself, through their
  # controls, while they are off screen, until its connection closes. It is made after the last once
  # there is a window for it, and deleted when it holds none and is not shown. When the connection
  # closes, each window setAside put there goes back to where it was, and the others join the
  # workspace shown. Lending again renames it. kInvalid for an empty or overlong name, and
  # kAccessDenied without `windows:automate`. See services/windows.md, Windows used off screen.
  lendWorkspace @54 (name :Text) -> ();

  # Says which window the caller shows a person now, or zero for none, until it says otherwise or
  # its connection closes. The window's program ranks as one showing a window (services/windows.md,
  # Program bands), and a window it opens without the focus goes to the caller's workspace. kNotFound
  # for a window windows does not list, kNotReady without lendWorkspace, and kAccessDenied without
  # `windows:automate`.
  useWindow @55 (window :UInt32) -> ();

  # Puts `window`, with its dialogs or the window it is a dialog of, in the caller's workspace; or
  # without `aside` takes it out of a workspace lent to any program, back to where it was. One that
  # opened there, or whose place has gone, joins the workspace shown, behind what is shown there.
  # The focus stays where it is, unless what had it moved. Nothing for one already where it is
  # asked to be. kNotFound for a window there is not, kInvalid for one no workspace holds and for
  # one of a program that launched the caller, as its terminal is, kNoMemory when there are as many
  # workspaces as there may be, kNotReady without lendWorkspace, and kAccessDenied without
  # `windows:automate`.
  setAside @56 (window :UInt32, aside :Bool) -> ();

  # Shows `window` and gives it the focus, as a person choosing it would, for a caller they are
  # using: one with the focus, or had it within ten seconds, or launched by the program with it, as
  # one in a terminal is. kNotReady for any other and while the session is locked, kNotFound for a
  # window there is not, kInvalid for one no workspace holds, and kAccessDenied without
  # `windows:automate`.
  showWindow @57 (window :UInt32) -> ();

  # Asks `window` to close, as its frame's close button does: its program decides, and may ask the
  # person first. kNotFound for a window there is not, kInvalid for one no workspace holds, and
  # kAccessDenied without `windows:automate`.
  closeWindow @58 (window :UInt32) -> ();

  # Sends `text` to the window that was current when it was asked, as a `text` event: at once where a
  # surface beside its caret has the keyboard (HudPlacement.caret), and otherwise once that window
  # has the focus again, within a second, and to no other. kInvalid for text that is empty, longer than
  # window::kMaximumInsertion or holds a control character or a line break, kIllegalSequence for
  # text that is not UTF-8, kNotFound with no current window, kNotReady while the session is locked
  # or a trusted window is open, and kAccessDenied without `windows:insert`. See
  # services/windows.md, Inserted text.
  insertText @59 (text :Text) -> ();
}

# What Compositor.showStatus does.
enum StatusAnswer {
  show @0;
  action @1;
  dismiss @2;
}

# What Compositor.setPlayback says.
enum MediaPlayback {
  # Nothing to play.
  none @0;
  # Something that could play but does not: paused, stopped or at its end.
  paused @1;
  playing @2;
}

enum MediaKey {
  # Play if paused, and pause if playing.
  playPause @0;
  # The next and the previous track, or what there is in their place.
  next @1;
  previous @2;
  # Stop playing and go back to the start.
  stop @3;
}

# What a remote control has a button for, which unlike a keyboard may tell play from pause.
enum RemoteButton {
  play @0;
  pause @1;
  stop @2;
  next @3;
  previous @4;
}

# What Compositor.screenshot takes a picture of.
enum ScreenshotSubject {
  # The whole of the current output.
  screen @0;

  # The focused window with its frame, and its dialogs, popups and menus, wherever they reach on its
  # output. While a popup or menu has focus, the window it belongs to, and while the panel or the
  # launcher has, the current window (currentWindow).
  window @1;

  # A rectangle of one output, which a person draws with the pointer.
  selection @2;
}

# One entry of the clipboard's history (Compositor.clipboardHistory).
struct ClipboardEntry {
  # Names it to the other calls, while the compositor runs.
  id @0 :UInt64;

  kind @1 :ClipboardEntryKind;

  # A text's start on one line; a file list's first file's name; an image's format, as "png";
  # otherwise its first format's name. Empty for a secret. At most 256 bytes of UTF-8.
  summary @2 :Text;

  # An image's size in pixels, from its header, or zeroes; and how many files a file list names.
  width @3 :UInt32;
  height @4 :UInt32;
  count @5 :UInt32;

  # Its formats' bytes together.
  bytes @6 :UInt64;

  # The program that copied it, as the Loader names it, and when, in seconds since the epoch.
  application @7 :Text;
  copied @8 :Int64;

  pinned @9 :Bool;
  current @10 :Bool;

  # Copied to join no history (ClipboardKeep `current`), so it is gone once another is current.
  transient @11 :Bool;
}

enum ClipboardEntryKind {
  text @0;
  image @1;
  files @2;
  other @3;
  secret @4;
}

interface Window {
  # Returns logical size and scale in 120ths (120 = 1.0, 180 = 1.5), and whether the window is
  # fullscreen, which a person or setFullscreen decides.
  #
  # `largestWidth` and `largestHeight` are the most content a floating window may have on the
  # screen, in logical units: the area below the panel less a frame, which setSize holds a size
  # within. `resized` says a person has resized this window by its frame since it opened, for a
  # client that sizes it to what it shows to stop at, as a file's preview does.
  #
  # `color` is the description the window's output prefers, the space it composes in, which a
  # window drawing in it is shown in without conversion (see setColor). An output lit in HDR prefers
  # the primaries it composes in, and gives what is drawn in them its place in its range.
  #
  # `headroom` is how many times brighter than ordinary white the output gets for a window that asks:
  # one unless it is lit in HDR or is a panel whose backlight can rise, whose headroom changes with
  # its brightness. A window with anything brighter to show draws it in the preferred primaries on
  # the extendedSrgb curve at this headroom, which an output lit in HDR shows without conversion.
  #
  # `refreshMillihertz` and `slowestRefreshMillihertz` are the fastest and slowest the window's
  # output refreshes, in thousandths of a hertz: equal where it refreshes at a fixed rate, and
  # apart where it is lit with variable refresh, which shows each frame as it is drawn, as often as
  # the fastest and as seldom as the slowest. Both zero where the output reports no rate.
  #
  # Answers immediately if `since` differs from the current generation; otherwise
  # waits for a change. Pass the last received generation to avoid missed updates.
  configure @0 (since :UInt32)
      -> (width :UInt32, height :UInt32, scale :UInt32, generation :UInt32, fullscreen :Bool,
          largestWidth :UInt32, largestHeight :UInt32, resized :Bool, color :ColorDescription,
          refreshMillihertz :UInt32, slowestRefreshMillihertz :UInt32, headroom :Float32 = 1);

  # Memory to draw into: `width` by `height` pixels in `format`, mapped writable by its holder.
  #
  # The compositor creates it rather than the client, so it can allocate memory it could later scan
  # out from directly, and so a client cannot hand it memory that would fault while it composes.
  #
  # The stride is returned rather than derived from the width, as with Output.mode, since an
  # allocator may align rows. The pages cover at least `stride` times `height` bytes, which is all a
  # client maps; a GPU allocation may have more after that. `buffer` identifies it in later calls.
  #
  # kInvalid for a zero or oversized dimension or a format the compositor does not take, which
  # xrgb2101010 is, and kNoMemory past eight buffers or when it cannot make one.
  #
  # Of video samples (nv12 or p010), `pages` and `stride` are the luma plane's and `chroma` and
  # `chromaStride` the chroma plane's, and `matrix` and `fullRange` say how they become colors:
  # luma from 16 to 235 and chroma from 16 to 240, in eight bits, unless `fullRange`. Ignored for
  # pixels, which have no `chroma`.
  acquire @1 (width :UInt32, height :UInt32, format :PixelFormat = xrgb8888,
              matrix :SampleMatrix = bt709, fullRange :Bool = false)
      -> (buffer :UInt32, pages :UInt32 $Rpc.handle(pageset), stride :UInt32,
          chroma :UInt32 $Rpc.handle(pageset), chromaStride :UInt32);

  # Disposes of a buffer. Returns kNotReady while displayed or referenced by an
  # outstanding commit, and kNotFound for an unknown buffer.
  release @2 (buffer :UInt32) -> ();

  # Submit buffer, rendered scale, configuration generation and damage atomically.
  # The scale can differ from the configured scale. Stale generations and zero scale
  # return kInvalid without changing the scene. An overlapping commit returns kNotReady.
  # The reply comes once the compositor has drawn the frame for the screen, or, where something may
  # still read a buffer it replaced, once the frame is on the screen, and names the buffers no
  # longer being read. Reuse released buffers for tear-free rendering. See services/windows.md,
  # Backends.
  #
  # Recommitting the current buffer is allowed and releases nothing. Clients using
  # this raw protocol must not modify displayed buffers if they require safe ownership.
  #
  # `ready`, when given, is an event end whose peer the buffer's producer holds: the buffer is
  # still being drawn, and the compositor shows it once the producer sets window::kFrameReady
  # (window/fence.h) on this end. The checks above are made at the call; until the signal the
  # previous buffer stays on screen, the commit is outstanding, and the committed buffer cannot be
  # released. A peer that closes without setting it fails the commit with kPeerClosed and changes
  # nothing. No release fence is returned: the reply already waits until the compositor has stopped
  # reading the buffers it names. See services/windows.md, Ready fences.
  #
  # `input` is the newest InputEvent time the window had read when it drew the frame, or zero. The
  # first frame to carry a time is the one that showed that input, and the compositor measures from
  # the time to the frame's presentation; see library/trace.md#input-to-photon.
  #
  # `target`, when not zero, is the earliest the frame is to be shown, in microseconds on the
  # monotonic clock, or with `relative`, in microseconds after the window's previous commit was
  # shown. The compositor holds the commit until the pass that is shown at the first refresh at or
  # after the target, or with `nearest`, at the refresh nearest it; on an output with variable
  # refresh, which has no refreshes to choose among, the frame is shown about at the target. Until
  # then the previous buffer stays on screen and the commit is outstanding, as for `ready`, which it
  # may be given with. A target more than a second away is taken as a second away. See
  # services/windows.md, Showing a frame at a time.
  #
  # `deadline` is the latest, in microseconds on the monotonic clock, that the window's next commit
  # can arrive and still be drawn for the next refresh, so a client can start drawing as late as it
  # dares. A commit arriving later is shown a refresh after. The time is a prediction from recent
  # passes, and moves from answer to answer. Zero where the compositor does not pace its passes, as
  # on the CPU, for a window that is not shown, and while nothing predicts a refresh. See
  # services/windows.md, Backends.
  #
  # `shown` is when the window's previous commit reached the screen, in microseconds on the
  # monotonic clock, as near as the compositor can tell: when the display reported the frame shown,
  # or on the CPU when its driver finished putting it there. Zero where that commit was not shown,
  # as for a window off the screen, and for a window's first commit. A frame's own time comes with
  # the answer to the commit after it, which arrives once that frame is on the screen.
  #
  # `opaqueAround`, for a translucent (argb8888) buffer, says it is translucent only where surfaces
  # embedded in this window are placed beneath it (embed): everywhere else its pixels are drawn as
  # opaque ones are, whatever their alpha, and hide what is below the window, so the compositor
  # draws nothing below them. A window whose pixels are opaque but for the holes it leaves for its
  # surfaces says so. It applies to this commit's buffer, and is ignored for an opaque one and on an
  # embedded surface's own channel. See services/windows.md, Embedded surfaces.
  commit @3 (buffer :UInt32, scale :UInt32, generation :UInt32, damage :List(Damage),
             ready :UInt32 $Rpc.handle(event), input :UInt64, opaqueAround :Bool,
             target :UInt64, relative :Bool, nearest :Bool)
      -> (released :List(UInt32), deadline :UInt64, shown :UInt64);

  # Events since the last call.
  #
  # Reads consume a single ordered queue and stay pending while it is empty, like Keyboard.read and
  # Stream.read. If a window stops reading, events are dropped once the queue is full; the
  # compositor does not stall.
  #
  # There is no filtering. A window that wanted only the pointer would still need focus changes, and
  # a subscription carrying that much would be this anyway.
  input @4 (count :UInt32) -> (events :List(InputEvent));

  # Requests an overlay's position and size in logical units, and returns what was granted.
  #
  # A method rather than a createWindow argument, since an overlay's size comes from measuring its
  # content, which needs the scale from `configure` first.
  #
  # The rectangle is clamped to the output, and one larger than the screen is shrunk rather than
  # rejected, so a client need not compute against a screen size it may have just learned. A granted
  # rectangle changes the configuration generation, so the client learns its content size through
  # `configure`.
  #
  # kNoCall for a window that is not an overlay: the layout places tiled windows and the panel has
  # its reserved area.
  setGeometry @5 (x :Int32, y :Int32, width :UInt32, height :UInt32)
      -> (x :Int32, y :Int32, width :UInt32, height :UInt32);

  # Sets the cursor shown over this window's content, by name: "text" over editable text, "hand"
  # over a link, "progress" while the window works but still takes input, "busy" while it does
  # not. Names are icons in the compositor's Cursors set
  # (icons/cursors.json); an empty name is the default arrow.
  #
  # A name rather than an image, so cursors follow the system theme and only a word crosses the
  # channel. kNotFound for an unknown name, leaving the previous cursor in place.
  #
  # Content only: over the compositor's frame, the frame chooses the cursor (a resize arrow on a
  # movable edge, the arrow elsewhere).
  setCursor @6 (name :Text) -> ();

  # Opens a dialog of this window: a framed window that floats centered over it, takes focus, and
  # keeps presses and focus from this window until it closes. Its own channel, as createWindow's
  # is. A dialog of the panel is centered over the screen. Size it with setSize.
  #
  # A modeless one does neither: it never takes the keyboard, and this window keeps its presses and
  # its focus, so typing here can change what the dialog shows, as a file's preview follows the
  # selection. See services/windows.md, Dialogs.
  #
  # kNoCall for an overlay, and kNoMemory if the compositor could not make it.
  dialog @7 (title :Text, modeless :Bool)
      -> (window :UInt32 $Rpc.handle(channel) $Rpc.speaks("Window"));

  # The content size this window would like while it floats, in logical units, and the size
  # granted: no larger than the screen, and no smaller than a frame can be. A floating window or
  # dialog takes it at once about its middle, which a configure reports, held as services/windows.md
  # describes under Floating windows, but a modeless dialog is placed
  # beside its parent again, until a person moves or resizes it; a tiled window keeps it for when it
  # is floated.
  #
  # A HUD surface or a menu takes the size at once instead, placed again where Window.hud's
  # placement or Window.menu's rule puts it, which a configure reports, and a trusted window takes
  # it centered on the screen.
  #
  # kNoCall for the panel and the other overlays, which have no frame, and kInvalid for a zero size.
  setSize @8 (width :UInt32, height :UInt32) -> (width :UInt32, height :UInt32);

  # Requests exclusive relative pointer input. See services/windows.md for eligibility,
  # revocation, queue ordering and device limitations. kNoCall for panel/overlay; kNotReady
  # if capture cannot be granted. Releasing is idempotent. State arrives through input.
  setRelativePointer @9 (enabled :Bool) -> ();
  # Opens an undecorated popup anchored to a rectangle in this window's content coordinates, which
  # may have no width or height: one of no height puts a popup placed below it with its top there,
  # as a tip shown in place over text is. The requested size is in logical units. `placement` says which side of the anchor it goes on;
  # where neither side has room, it goes on the larger and is shrunk, and along the other axis it
  # is held inside the output. The reply's rectangle is relative to this window's content. The
  # popup has its own Window channel.
  #
  # An interactive popup may open popups of its own, as a menu opens a submenu, so a window's
  # popups form a chain. A popup takes keyboard focus while the caption of the window the chain
  # belongs to stays active. Focus moving among the chain's popups keeps them all open, a submenu
  # included while its menu is clicked, for the client to close; focus leaving them, or its
  # owner's removal, hiding or placement changing, requests a popup's closure and withdraws it
  # from drawing and input, as it does its popups'. Closing a focused popup returns focus to the
  # nearest owner still open. An owner has one interactive popup at a time, which a new one
  # replaces, and one tooltip, which a new tooltip replaces. placePopup moves a popup and
  # setPopupShown hides one, each without closing it.
  # With `tooltip`, the owner need only be visible. The popup is excluded from input hit testing
  # and keyboard focus, has no popups, and remains until replaced or closed, or its owner is
  # removed, hidden or moved. Clients manage hover delays and dismissal on pointer crossings or
  # user interaction.
  # kNoCall for a tooltip, an independently positioned overlay, a HUD surface or the trusted
  # window; kNotReady for a hidden owner, or one asking for an interactive popup that neither has
  # focus nor owns the focused popup; kInvalid for invalid dimensions or an anchor outside the
  # owner; and kNoMemory if its channel cannot be created. See services/windows.md, Anchored
  # popups.
  popup @10 (x :Int32, y :Int32, anchorWidth :UInt32, anchorHeight :UInt32,
             width :UInt32, height :UInt32, tooltip :Bool, placement :PopupPlacement = below)
      -> (window :UInt32 $Rpc.handle(channel) $Rpc.speaks("Window"), x :Int32, y :Int32,
          width :UInt32, height :UInt32);

  # Shared, session-scoped data, held in each of the formats a write offers, as a list of files
  # may be offered both as paths for a file manager and as their text. A write replaces every
  # format; an empty list clears the clipboard. Bytes are preserved without normalization; there
  # are no ownership callbacks.
  #
  # A write's items carry their bytes in the message while they come to at most
  # window::kInlineClipboardBytes (32 KB) together, and otherwise in `pages`, one anonymous
  # pageset holding every item's bytes, each at its `offset` for its `size`, with kRead and kAlloc,
  # which the compositor copies before it checks them. `keep` says whether it joins the history,
  # and `expires`, when not zero, clears the clipboard that many microseconds later if it still
  # holds this write.
  #
  # A read answers a format's bytes in `data` up to window::kInlineClipboardBytes, and otherwise
  # in `pages`, a pageset of the reader's own holding `size` bytes; a format it does not hold reads
  # as empty. clipboardFormats lists the formats it holds, in the order the write gave them, with
  # their sizes, and its generation, which changes whenever what it holds does.
  #
  # kInvalid when the formats' data together exceeds window::kMaximumClipboardBytes (64 MB), for
  # more than window::kMaximumClipboardFormats formats, for a format named twice or not a MIME type
  # window::validClipboardFormat takes, for bytes in the message past the inline bound or beside a
  # pageset, and for a pageset that is not anonymous, is revocable, lacks kRead or kAlloc, or is
  # too small; kIllegalSequence for "text/plain" that is not UTF-8; kNoMemory when the copy cannot
  # be held; kNoCall without a clipboard host; kAccessDenied, for writes and reads alike, unless
  # the window with keyboard focus is the same program's. See services/windows.md, Clipboard.
  writeClipboard @11 (items :List(ClipboardItem), pages :UInt32 $Rpc.handle(pageset),
                      keep :ClipboardKeep, expires :UInt64) -> ();
  readClipboard @12 (format :Text)
      -> (data :Data, pages :UInt32 $Rpc.handle(pageset), size :UInt64);
  clipboardFormats @21 () -> (formats :List(Text), sizes :List(UInt64), generation :UInt64);

  # Changes the caption and, in a stack, this window's tab. Empty text clears the title.
  # kInvalid above window::kMaximumTitleBytes (4096 bytes), kIllegalSequence for a title that is
  # not UTF-8, as for createWindow and dialog. The reply acknowledges the
  # change; drawing follows asynchronously. Configuration and content buffers are unchanged.
  setTitle @13 (title :Text) -> ();

  # Requests every key while this window has focus, the Super keys and the compositor's shortcuts
  # included, except Super+Escape, which ends it. For a program that passes keys on to another
  # machine. See services/windows.md for eligibility and what ends it. kNoCall for the panel and
  # overlays; kNotReady if capture cannot be granted. Releasing is idempotent. State arrives
  # through input as keyboardCaptureChanged.
  setKeyboardCapture @14 (enabled :Bool) -> ();

  # Sets the cursor shown over this window's content to a picture of the client's, for a program
  # that shows another machine's cursor: `width` by `height` premultiplied pixels in little-endian
  # 0xAARRGGBB, rows packed, the hotspot in its own pixels, and `scale` how many of its pixels make
  # a logical unit, in 120ths, as commit's scale. The compositor resamples it to the output. A width
  # and height of 0 hide the cursor over the content. setCursor goes back to a named cursor.
  #
  # Over the frame, the frame still chooses. kInvalid for pixels that are not width × height × 4
  # bytes, a side over window::kMaximumCursorSide (256) or more than window::kMaximumCursorBytes
  # (48 KB), a hotspot outside the picture, or a zero scale.
  setCursorImage @15 (width :UInt32, height :UInt32, hotspotX :UInt32, hotspotY :UInt32,
                      scale :UInt32, pixels :Data) -> ();

  # Another channel to this window, for a thread or library of the client's that draws it on its own,
  # as a Vulkan swapchain does: calls on it act on the same window, sharing its configuration, its
  # buffers and its one outstanding commit. Buffers acquired or attached through a channel are
  # released when it closes, each once nothing shows it. The window still ends when the channel
  # createWindow, dialog or popup gave closes, which ends the others too. Every channel reads the one
  # input queue, so only one should. See services/windows.md, Buffers drawn on a GPU.
  connect @16 () -> (window :UInt32 $Rpc.handle(channel) $Rpc.speaks("Window"));

  # Makes memory the client drew on the GPU a buffer of this window, as acquire makes one in memory
  # the compositor allocates: `resource` is a channel to a GpuResource of the GPU the compositor
  # composes with (drivers/gpu.capnp), and is consumed. The pixels are `width` by `height` in
  # `format`, `stride` bytes apart from `offset` bytes into the memory, tiled as the DRM format
  # modifier `modifier` says: zero, for linear, or one of the GPU's presentModifiers. `planes` are
  # the layout's memory planes after the pixels, in order, as many as the modifier has: none for
  # linear and plain tiles, and its compression metadata for a layout with DCC. An argb8888
  # buffer is blended over what is beneath the window, as an acquired one is. The memory stays
  # charged to the client's GPU context. The compositor only samples it, and the commit that
  # replaces it reports when it has stopped, as for any buffer. Commit it with a ready fence, or once
  # the GPU has finished drawing it, and a buffer with compression metadata once its drawing has been
  # made presentable, as Vulkan's present layout makes it.
  #
  # Of video samples (nv12 or p010), as a decoder on the GPU leaves a picture, `stride` and `offset`
  # are the luma plane's, the one plane in `planes` is the chroma, in `chroma` where that is given,
  # a channel to the GpuResource holding it as `resource` is, and in `resource` otherwise; `matrix`
  # and `fullRange` say how they become colors, as for acquire, and are ignored for pixels. Both
  # planes are tiled as `modifier` says, in a layout with no memory planes of its own after each:
  # linear, and Intel's Tile4, compressed or not. A driver may give each plane through a resource of
  # its own, even where both lie in the same memory.
  #
  # kNoCall where the compositor composes on the CPU or its GPU cannot share memory, kNotFound for a
  # resource of another GPU, kInvalid for a zero or oversized dimension, rows narrower than the
  # width, a format or layout the compositor does not sample, planes that are not the layout's, or
  # a layout larger than the memory, and kNoMemory past eight buffers, or for a surface embedded in
  # a window, window::kMaximumEmbeddedAttached attached ones.
  attach @17 (resource :UInt32 $Rpc.handle(channel) $Rpc.speaks("GpuResource"), width :UInt32,
              height :UInt32, format :PixelFormat, stride :UInt32, offset :UInt32, modifier :UInt64,
              planes :List(BufferPlane), matrix :SampleMatrix = bt709, fullRange :Bool = false,
              chroma :UInt32 $Rpc.handle(channel) $Rpc.speaks("GpuResource"))
      -> (buffer :UInt32);

  # Opens a HUD surface of the panel: an overlay with no frame that the compositor places by
  # `placement`, drawn above every other window, fullscreen ones included, and in no workspace.
  # `width` and `height` are its content size in logical units, held inside the output; setSize
  # changes it later, placed again by the same rule. The reply is the granted rectangle in output
  # coordinates. Its own Window channel, which closes with the panel's.
  #
  # An interactive one takes keyboard focus, whether or not the panel has it, and on closing gives it
  # back to the window that had it, if that is still shown and nothing else took focus meanwhile.
  # An interactive notification takes the pointer but not focus as it opens, since it appears
  # unasked, and takes focus only when pressed. A passive one is outside the seat, as a tooltip is:
  # pointer input and focus pass through it.
  #
  # With `caret` placement, an interactive one borrows the keyboard of the window it types into. With
  # `over` placement, it lies over the content of the window `over` names, as Compositor.windows
  # numbers it, at that window's size rather than `width` and `height`, and setSize leaves it so.
  #
  # kNoCall for any window but the panel, kInvalid for a zero dimension, kNotFound for an `over`
  # window that Compositor.windows does not list or that is not on screen, and kNoMemory past the
  # overlay limit or when its channel cannot be created. See services/windows.md, HUD surfaces.
  hud @18 (width :UInt32, height :UInt32, placement :HudPlacement, interactive :Bool,
           over :UInt32 = 0)
      -> (window :UInt32 $Rpc.handle(channel) $Rpc.speaks("Window"), x :Int32, y :Int32,
          width :UInt32, height :UInt32);

  # Opens this window's menu: a popup, as Window.popup makes one, that the compositor places with
  # its top left corner below the caption icon, or at the content's top left where there is no
  # caption. `width` and `height` are its content size in logical units; setSize changes it later,
  # placed again by the same rule. The reply is the granted rectangle in this window's content
  # coordinates. Focus, dismissal and the one interactive popup at a time are a popup's, and it
  # may open popups of its own.
  #
  # kNoCall for an overlay, kNotReady for a hidden or unfocused owner, kInvalid for a zero or
  # oversized dimension, and kNoMemory if its channel cannot be created. See services/windows.md,
  # Window menus.
  menu @19 (width :UInt32, height :UInt32)
      -> (window :UInt32 $Rpc.handle(channel) $Rpc.speaks("Window"), x :Int32, y :Int32,
          width :UInt32, height :UInt32);

  # Says where the panel shows each workspace, replacing what it said before, so a window dragged
  # by its caption or tab and dropped on one is sent to that workspace, as Super+Shift and the
  # workspace's number sends it. While the pointer is over one, the target is shown as the place
  # the window would go. A target naming no workspace, or the one the window is in, is passed over,
  # and one reaching outside the panel is clipped to it. See services/windows.md, Workspaces.
  #
  # kNoCall for any window but the panel, and kInvalid for more than
  # window::kMaximumWorkspaceTargets (32).
  setWorkspaceTargets @20 (targets :List(WorkspaceTarget)) -> ();

  # Asks for this window to enter or leave fullscreen, as Super+Enter does. A person can still take
  # it out and put it back, and whatever else leaves fullscreen for Super+Enter, such as focusing
  # another window, leaves it for this too, so a client follows `configure`'s `fullscreen` rather
  # than what it asked for. The reply says whether the window is fullscreen once the request is
  # handled; a configure brings the size that goes with it.
  #
  # Entering needs the window to be shown and focused, or to own the focused popup, since only the
  # window in use may take the screen, or for a modeless dialog, which is never focused, its parent
  # to be; leaving needs neither. kNoCall for the panel, an overlay or a modal dialog, none of which
  # can be fullscreen, and kNotReady for entering from a window that is hidden or unfocused. See
  # services/windows.md, Layout and decorations.
  setFullscreen @22 (enabled :Bool) -> (fullscreen :Bool);

  # Moves or resizes this window, a popup Window.popup opened, as that call would have placed it
  # with these arguments, without closing it: its channel, buffers and popups stay, and the reply is
  # the granted rectangle in its owner's content coordinates. A new size reaches the popup through
  # `configure`. A hidden popup takes the place for when it is shown again.
  #
  # Kept open, a popup changes place without the request a new one makes for focus and replacement,
  # but its owner moving, hiding or changing scale still withdraws a shown one.
  #
  # kNoCall for any window but a popup Window.popup opened; kNotReady for one withdrawn, or whose
  # owner is gone or has no content; and kInvalid as Window.popup refuses the arguments. See
  # services/windows.md, Anchored popups.
  placePopup @23 (x :Int32, y :Int32, anchorWidth :UInt32, anchorHeight :UInt32,
                  width :UInt32, height :UInt32, placement :PopupPlacement = below)
      -> (x :Int32, y :Int32, width :UInt32, height :UInt32);

  # Hides this window, a popup Window.popup opened, or shows it again, without closing it, so a
  # client that hides and shows the same popup keeps one window, and what draws it, throughout.
  #
  # A hidden popup is out of drawing and input, and gives up focus as a closing one does. The popups
  # it opened are withdrawn, but it is not: it stays open while its owner moves, hides or changes
  # scale, until it is closed or its owner closes. Hidden, it is not its owner's popup or tooltip, so
  # opening another neither replaces nor is refused for it.
  #
  # Shown again, it is placed where its last placePopup or Window.popup put it, now relative to where
  # its owner is, and replaces the owner's interactive popup or tooltip as a new one does; an
  # interactive one takes focus. It shows the last buffer committed until it commits another. The
  # reply is its rectangle in its owner's content coordinates.
  #
  # kNoCall as placePopup; kNotReady as placePopup, or for showing as Window.popup refuses an owner
  # that is hidden or, for an interactive popup, unfocused; and kInvalid for showing one whose anchor
  # its owner no longer reaches. See services/windows.md, Anchored popups.
  setPopupShown @24 (shown :Bool) -> (x :Int32, y :Int32, width :UInt32, height :UInt32);

  # Starts dragging `items` out of this window, which must hold the left button it pressed in its
  # content, offering `actions` (window/drag.h's bits) for their drop. From here until the release
  # the content under the pointer, this window's included, hears the drag rather than the pointer
  # (InputKind.dragEnter) and answers with acceptDrag; the release drops it where the answer was
  # an action, and this window hears dragEnded. Escape or cancelDrag ends it without a drop. Only
  # the window it is dropped on reads `items`, and only after the drop (dropped).
  #
  # With an icon size, `icon` is a window of that many logical units the compositor shows under the
  # pointer, its point (`hotspotX`, `hotspotY`) on the pointer's tip, above every other window
  # and taking no input, until the drag ends; the client draws it as any window, translucent if it
  # likes. Without one, `icon` is no channel and the cursor alone shows the drag, or nothing does
  # while a finger on a touchscreen holds it.
  #
  # `files` are files and folders this window's program sees that the drop hands to the program
  # whose window it lands on, which sees them from then on as this one does, read only where this
  # one may only read: the Open service gives them (Open.give) before that window can read what was
  # dropped. A drop on a window of the same program gives nothing.
  #
  # With `carries`, the drag carries a window of this program, as a tab torn out of a browser's tab
  # strip does. While it is over nothing that takes it, the compositor shows where a window would go
  # if it were dropped there, as it does for a window dragged by its caption, and the icon only then.
  # Released there, it ends with no action and with a `placement` (InputEvent.placement) for the
  # window to open or move there. See services/windows.md, Carrying a window.
  #
  # The items, their bytes in the message or in `pages` as writeClipboard's are, are held to the
  # clipboard's bounds and checked as writeClipboard checks them, with the same errors, and the
  # files' paths count toward its bytes. kInvalid also for no action, an
  # icon over window::kMaximumDragIcon a side, more than window::kMaximumDragFiles files or a path
  # that is not absolute or holds `.` or `..`; kNotReady for a window not holding a press in its
  # content, or while a drag or relative pointer capture is under way; kNoCall where the compositor
  # has no drag and drop; and kNoMemory if the icon cannot be made. See services/windows.md, Drag
  # and drop.
  drag @25 (items :List(ClipboardItem), actions :UInt8, iconWidth :UInt32, iconHeight :UInt32,
            hotspotX :UInt32, hotspotY :UInt32, files :List(DraggedFile), carries :Bool = false,
            pages :UInt32 $Rpc.handle(pageset))
      -> (icon :UInt32 $Rpc.handle(channel));

  # The answer to a dragEnter or dragMotion: the action a drop where the drag is now would take, one
  # of those offered, or 0 for none, which the cursor shows. kNotReady for a window the drag is not
  # over, and kInvalid for more than one action or one not offered.
  acceptDrag @26 (action :UInt8) -> ();

  # What the drag last dropped on this window holds, in every format it was dragged in, until
  # another drag starts, answered once the files it carried have been given to this window's
  # program, or failed to be: their bytes in the message while they come to at most
  # window::kInlineClipboardBytes together, and otherwise in `pages`, a pageset of the reader's own
  # holding each item's bytes at its `offset`. kNotFound for a window no drag was dropped on.
  dropped @27 () -> (items :List(ClipboardItem), pages :UInt32 $Rpc.handle(pageset));

  # Ends a drag this window started without a drop, as Escape does. Nothing while it has none.
  cancelDrag @28 () -> ();

  # Says what this window's commands are, replacing what it said before, so the launcher can find
  # them while the window is current and the guide to the keys can list them
  # (Compositor.currentCommands). The window answers its keys itself; the compositor only sends it
  # `command` for one the launcher chose.
  #
  # kInvalid for more than window::kMaximumCommands, an id that is empty, too long, not lower-case
  # letters, digits and hyphens, or repeated, an empty title, a text too long or too many keywords,
  # and kIllegalSequence for text that is not UTF-8. A refusal leaves what was said before. See
  # services/windows.md, Window commands.
  setCommands @29 (commands :List(WindowCommand)) -> ();

  # Says what this window's program is doing, which its tab, its workspace's button and the bar show
  # as a mark, in place of what it said before; `none` takes it away. It goes with the window.
  #
  # `shown` is the state it is taken as: `none` for a `new` or `failed` one while the window has the
  # keyboard focus, since a person is looking at it. A person focusing the window takes such a one
  # away too, and sends `statusSeen`.
  #
  # kInvalid for a line over window::kMaximumStatusLine bytes or with control characters, progress
  # past 1, more than window::kMaximumStatusActions buttons, or a button with an id that is not a
  # command's, repeated, or with an empty title or one over window::kMaximumStatusTitle bytes;
  # kIllegalSequence for text that is not UTF-8; and kNoCall for the panel, an overlay or a dialog. A
  # refusal leaves what was said before. See services/status.md.
  setStatus @37 (status :Statuses.StatusRecord) -> (shown :Statuses.StatusState);

  # Says how this window's program comes back to it after the computer restarts, in place of what it
  # said before; one with no id says that it does not come back. A person closing the window, or the
  # program closing it, forgets it. A window of the program's asleep under the same id goes, since
  # this one is it.
  #
  # `kept` is whether it was kept: a program that was not opened as itself (security.md#identity), as
  # one run from a shell, is answered and nothing is. kInvalid for a record past window/restore.h's
  # bounds, kExists when another of the program's open windows has the id, and kNoCall for the panel,
  # an overlay or a dialog. See services/restore.md.
  setRestore @38 (restore :Restores.RestoreRecord) -> (kept :Bool);

  # The restore ids of this window's program's windows that are asleep, so that it can let go of
  # what else it keeps for windows that are no more.
  asleep @39 () -> (ids :List(Text));

  # Offers this window's controls to programs given `windows:automate`: answers once one asks
  # (Compositor.automate) with this window's end of a channel that program holds the other end of,
  # on which the window serves Automation (library/automation/automation.capnp). Call it again for
  # the next. A window that has never called it cannot be reached, and one that stops calling it has
  # askers wait, up to window::kMaximumAutomationWaiting of them. One call at a time: kBusy for
  # another while one waits. kNoCall for the trusted window, whose questions only a person may
  # answer, and for a window that takes no input. See services/windows.md, Automation.
  automation @30 () -> (automation :UInt32 $Rpc.handle(channel));

  # Brings this window forward and gives it focus, as a person choosing it would: the workspace it is
  # on is shown, it is shown in its stack, it is raised if it floats, and another window's
  # fullscreen there ends. Only once its program has been allowed to (Compositor.allowActivation),
  # which a person opening the application again does. kAccessDenied otherwise, and kNoCall for the
  # panel, an overlay or a dialog. See services/windows.md, Activation.
  #
  # The panel's toast (HudPlacement.toast) is given the keyboard, which its window gives back as it
  # closes; kNotReady while the session is locked or a trusted window is open.
  activate @31 () -> ();

  # What the pixels of the window's next commit, and of later ones until another call, are: their
  # primaries and white point and their transfer function, or the configuration's preferred
  # description. A window that never calls this is sRGB. The compositor converts each to the space
  # its output composes in, clipping colors outside it, and tone maps those brighter than their
  # reference white. See services/color.md, Describing a window's pixels.
  #
  # kInvalid for chromaticities that are no display's, parameters that are not a curve the
  # compositor can invert, luminances outside 1 to 10000 cd/m² that are not zero, a headroom
  # outside 1 to 125, or custom named primaries, which are given as chromaticities instead.
  setColor @32 (description :ColorDescription) -> ();

  # A surface embedded in this window, which another program may draw into, as the program that
  # decodes a film shown in this window draws its pictures: `channel` serves it as a Window, of which
  # it takes configure, acquire, release, commit, attach and setColor, and answers anything else
  # kNoCall. The compositor draws its buffers beneath this window's own, scaled to fill the
  # rectangle placeEmbedded gives it, and clipped to the window's content, so it shows where this
  # window's buffer is translucent (argb8888) and transparent, and what this window draws there,
  # such as a film's controls, is drawn over it; it takes no input, which goes to this window. Its
  # configuration gives that rectangle's size in pixels, at a scale of 120, since what is drawn into
  # it is scaled to the rectangle and has no size in logical units of its own, and changes as the
  # rectangle changes size; its commits take any size of buffer, generation and scale. It shows
  # nothing until it is placed and commits a buffer, and goes with this window, or once its channel
  # has closed and this window commits again. It holds at most four buffers it acquired and
  # window::kMaximumEmbeddedAttached (32) it attached. `surface` names it to placeEmbedded. kNoCall
  # on an embedded surface's own channel, and kNoMemory past window::kMaximumEmbedded (4) surfaces
  # a window has open. See services/windows.md, Embedded surfaces.
  embed @33 () -> (surface :UInt32, channel :UInt32 $Rpc.handle(channel) $Rpc.speaks("Window"));

  # Places the embedded surface `surface` beneath the rectangle `x`, `y`, `width` by `height` of
  # this window's buffer, in its pixels, from this window's next commit on, so it moves with what
  # the window draws around it and over it. An empty rectangle takes it off the window until it is placed again.
  # kNotFound for a surface this window has not embedded, or one whose channel has closed.
  placeEmbedded @34 (surface :UInt32, x :UInt32, y :UInt32, width :UInt32, height :UInt32) -> ();

  # Moves this tiled window where a drag of its program that carried a window was released
  # (InputEvent.placement), as dropping its caption there would, and focuses it: a browser window
  # whose only tab was dragged out of its strip goes where the tab was dropped. The placement is
  # used once, by the program whose drag left it, within window::kPlacementMicroseconds of the
  # release. kNotFound for a placement this window's program does not hold, and kNoCall for the
  # panel, an overlay or a dialog. See services/windows.md, Carrying a window.
  place @35 (placement :UInt32) -> ();

  # The latest refresh of the window's output the compositor knows the time of, in microseconds on
  # the monotonic clock, and how often the output refreshes at fastest, in thousandths of a hertz as
  # `configure` gives it: for a client that times its drawing by a clock of its own to keep that
  # clock in step with the output's refreshes, which follow `refresh` a period apart while the
  # output refreshes at a fixed rate. With variable refresh `refresh` is when the output last showed
  # a frame. The time may be old, from when the compositor last presented on the output. Zero where
  # it knows of none, as where it composes on the CPU, whose presents it does not see reach the
  # screen. See services/windows.md, Keeping in step with the refreshes.
  refreshed @36 () -> (refresh :UInt64, refreshMillihertz :UInt32);

  # Says where the caret is that typing goes to, in logical units of this window's content, whether
  # or not the window has the focus, replacing what it said before: what the desktop shows for typing
  # there opens beside it (HudPlacement.caret). A zero width or height is none, as is one outside the
  # content, and is what a window starts with. kNoCall for an embedded surface, and kInvalid for one
  # farther from the content's corner, or larger, than a window can be. See services/windows.md,
  # Inserted text.
  setCaret @40 (x :Int32, y :Int32, width :UInt32, height :UInt32) -> ();

  # Whether what is beneath this translucent window shows through it as through smoked glass, blurred
  # and darkened. Where the compositor draws no effects, as on the CPU, `plain`, 0xAARRGGBB and not
  # premultiplied, is drawn beneath the window instead, so the window can leave more to be seen
  # through it than would be readable without the glass. A window starts without. kNoCall for an
  # embedded surface. See services/windows.md, Translucent windows.
  setBackdrop @41 (glass :Bool, plain :UInt32) -> ();
}
