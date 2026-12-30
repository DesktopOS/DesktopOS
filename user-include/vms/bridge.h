/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The protocol of the Linux guest's window bridge
 *   Desktop VM Manager
 **********************************************************/
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// What the window bridge, the Wayland compositor in the Linux guest, and the worker that runs the
// guest say to each other on one vsock connection, which the bridge makes to
// DESKTOP_BRIDGE_PORT of the host. services/vms/bridge.md is the protocol's description; the bridge
// is in DesktopOS-Ports (linux-windows), which is built with this header from the SDK.
//
// A message is a header, then its structure, then whatever bytes follow it. Every field is
// little-endian. Sizes and positions are in logical units unless they say pixels, and a scale is in
// 120ths.
#define DESKTOP_BRIDGE_VERSION 5u
#define DESKTOP_BRIDGE_PORT 1028u

typedef struct desktop_bridge_header {
  uint32_t type;
  // Of what follows the header, at most DESKTOP_BRIDGE_MOST_PAYLOAD.
  uint32_t length;
} desktop_bridge_header;

// So that a whole message fits in one channel message.
#define DESKTOP_BRIDGE_MOST_PAYLOAD (65536u - 8u)

enum desktop_bridge_type {
  // From the bridge.
  DESKTOP_BRIDGE_HELLO = 1,
  DESKTOP_BRIDGE_OPEN = 2,
  DESKTOP_BRIDGE_CLOSE = 3,
  DESKTOP_BRIDGE_TITLE = 4,
  DESKTOP_BRIDGE_RESIZE = 5,
  DESKTOP_BRIDGE_PLACE = 6,
  DESKTOP_BRIDGE_SET_FULLSCREEN = 7,
  DESKTOP_BRIDGE_PIXELS = 8,
  DESKTOP_BRIDGE_ATTACH = 9,
  DESKTOP_BRIDGE_DETACH = 10,
  DESKTOP_BRIDGE_COMMIT = 11,
  DESKTOP_BRIDGE_CURSOR_PICTURE = 12,
  DESKTOP_BRIDGE_CURSOR_NAME = 13,
  DESKTOP_BRIDGE_CAPTURE_POINTER = 14,
  DESKTOP_BRIDGE_CAPTURE_KEYBOARD = 15,
  DESKTOP_BRIDGE_ACTIVATE = 16,
  DESKTOP_BRIDGE_ITEM = 17,
  DESKTOP_BRIDGE_ITEM_DATA = 18,
  DESKTOP_BRIDGE_COPY = 19,
  DESKTOP_BRIDGE_DRAG = 20,
  DESKTOP_BRIDGE_ACCEPT_DRAG = 21,
  DESKTOP_BRIDGE_CANCEL_DRAG = 22,
  DESKTOP_BRIDGE_READ = 23,
  DESKTOP_BRIDGE_HOLD = 24,
  DESKTOP_BRIDGE_OPEN_LINK = 25,
  DESKTOP_BRIDGE_CHOOSE = 26,
  DESKTOP_BRIDGE_CANCEL_CHOOSE = 27,
  DESKTOP_BRIDGE_STATUS = 28,
  DESKTOP_BRIDGE_TRAY = 29,
  DESKTOP_BRIDGE_TRAY_MENU = 30,
  DESKTOP_BRIDGE_TRAY_GONE = 31,
  DESKTOP_BRIDGE_ASKED = 32,
  DESKTOP_BRIDGE_CARET = 33,

  // From the worker.
  DESKTOP_BRIDGE_WELCOME = 64,
  DESKTOP_BRIDGE_CONFIGURE = 65,
  DESKTOP_BRIDGE_PLACED = 66,
  DESKTOP_BRIDGE_CLOSED = 67,
  DESKTOP_BRIDGE_DONE = 68,
  DESKTOP_BRIDGE_ATTACHED = 69,
  DESKTOP_BRIDGE_INPUT = 70,
  DESKTOP_BRIDGE_FORMATS = 71,
  DESKTOP_BRIDGE_DATA = 72,
  DESKTOP_BRIDGE_APPEARANCE = 73,
  DESKTOP_BRIDGE_CHOSEN = 74,
  DESKTOP_BRIDGE_ANSWERED = 75,
  DESKTOP_BRIDGE_TRAY_USED = 76,
  DESKTOP_BRIDGE_INSERT = 77,
};

// HELLO: the first message, sent once the bridge is connected. `instance` is a number the bridge
// drew at random as it started, the same on each connection it makes, or zero if it had none. A
// window's number is never used again in one run of the bridge, so the two name a window even where
// the guest was saved with it open and resumed in another worker.
typedef struct desktop_bridge_hello {
  uint32_t version;
  // Reserved, zero.
  uint32_t flags;
  uint64_t instance;
} desktop_bridge_hello;

// ASKED: the bridge has asked, after WELCOME, for every window it had open. It has no structure.

// WELCOME: the worker's answer, which APPEARANCE follows. The screen programs are told they are on,
// the host's first output. `modifiers` DRM format modifiers follow, eight bytes each, the layouts
// of GPU memory ATTACH may have; with none, the host composes on the CPU, and takes PIXELS only.
typedef struct desktop_bridge_welcome {
  uint32_t version;
  uint32_t width;
  uint32_t height;
  uint32_t scale;
  uint32_t modifiers;
} desktop_bridge_welcome;

// APPEARANCE: how the host's programs look, after WELCOME and as it changes: whether the color
// scheme is a dark one, and the fonts of window text and of terminal text, each with its size.
// `ui_length` bytes of the window text's family follow, then `monospace_length` of the terminal
// text's, both UTF-8.
typedef struct desktop_bridge_appearance {
  uint32_t dark;
  uint32_t ui_size;
  uint32_t monospace_size;
  uint32_t ui_length;
  uint32_t monospace_length;
} desktop_bridge_appearance;

// OPEN: makes a host window, which `window`, a number the bridge has not used for another, names
// from then on. `title_length` bytes of its title follow, then `application_length` of the
// identifier of the program it is for, both UTF-8. The worker answers with CONFIGURE, after PLACED
// for a popup, or with CLOSED.
enum desktop_bridge_kind {
  DESKTOP_BRIDGE_WINDOW = 0,
  // Of `parent`, modal to it.
  DESKTOP_BRIDGE_DIALOG = 1,
  // Of `parent`, a window or another popup, as desktop_bridge_place says. A tooltip takes no input.
  DESKTOP_BRIDGE_POPUP = 2,
  DESKTOP_BRIDGE_TOOLTIP = 3,
};

// OPEN's flags.
#define DESKTOP_BRIDGE_FULLSCREEN (1u << 0)
// Floats at the size it asks for, as a window of one size does.
#define DESKTOP_BRIDGE_FLOATING (1u << 1)
// Its pixels have alpha, and the color is premultiplied by it.
#define DESKTOP_BRIDGE_TRANSLUCENT (1u << 2)

// Which side of its anchor a popup opens on, as window.capnp's PopupPlacement.
enum desktop_bridge_side {
  DESKTOP_BRIDGE_BELOW = 0,
  DESKTOP_BRIDGE_RIGHT = 1,
  DESKTOP_BRIDGE_LEFT = 2,
};

// Where a popup goes: beside the anchor, a rectangle of its parent's content.
typedef struct desktop_bridge_anchor {
  int32_t x;
  int32_t y;
  uint32_t width;
  uint32_t height;
  uint32_t side;
} desktop_bridge_anchor;

typedef struct desktop_bridge_open {
  uint32_t window;
  uint32_t kind;
  uint32_t parent;
  uint32_t flags;
  // What a dialog, popup or floating window asks for.
  uint32_t width;
  uint32_t height;
  desktop_bridge_anchor anchor;
  uint32_t title_length;
  uint32_t application_length;
} desktop_bridge_open;

// CLOSE, from the bridge: the window is gone in Linux. CLOSED, from the worker: it is gone on the
// host, or could not be opened. Either way the number is not used again, and what is still on its
// way for it is ignored. ACTIVATE: the window asks to be brought forward.
typedef struct desktop_bridge_window {
  uint32_t window;
} desktop_bridge_window;

// TITLE: the title, UTF-8, follows.
typedef desktop_bridge_window desktop_bridge_title;

// RESIZE: a dialog or floating window asks for another size. CONFIGURE follows with what it got.
typedef struct desktop_bridge_resize {
  uint32_t window;
  uint32_t width;
  uint32_t height;
} desktop_bridge_resize;

// PLACE: a popup moves, or asks for another size. PLACED: where it went, in its parent's content.
typedef struct desktop_bridge_place {
  uint32_t window;
  uint32_t width;
  uint32_t height;
  desktop_bridge_anchor anchor;
} desktop_bridge_place;

typedef struct desktop_bridge_placed {
  uint32_t window;
  int32_t x;
  int32_t y;
  uint32_t width;
  uint32_t height;
} desktop_bridge_placed;

// SET_FULLSCREEN, CAPTURE_POINTER, CAPTURE_KEYBOARD: asks for it, or gives it up. CONFIGURE or
// INPUT says what came of it.
typedef struct desktop_bridge_switch {
  uint32_t window;
  uint32_t on;
} desktop_bridge_switch;

// CONFIGURE: the size and scale to draw the window at, as the host's generation `generation`. With
// DESKTOP_BRIDGE_FULLSCREEN in `flags` it covers the screen. `refresh` is how often the output
// refreshes, in thousandths of a hertz, or zero where it is not known.
typedef struct desktop_bridge_configure {
  uint32_t window;
  uint32_t width;
  uint32_t height;
  uint32_t scale;
  uint32_t generation;
  uint32_t flags;
  uint32_t refresh;
} desktop_bridge_configure;

typedef struct desktop_bridge_rectangle {
  uint32_t x;
  uint32_t y;
  uint32_t width;
  uint32_t height;
} desktop_bridge_rectangle;

// PIXELS: part of the window's next picture, `width` by `height` pixels. The part's rows follow,
// packed, four bytes a pixel, 0xAARRGGBB. The worker keeps the picture, and what no PIXELS says is
// as it was, or nothing yet in a picture of another size than the last.
typedef struct desktop_bridge_pixels {
  uint32_t window;
  uint32_t width;
  uint32_t height;
  desktop_bridge_rectangle area;
} desktop_bridge_pixels;

// ATTACH: makes GPU memory, the virtio GPU's resource `resource`, a buffer of the window, named
// `buffer`, which is not zero, from then on. `format` is the DRM format, and `modifier` the DRM
// format modifier, of which the pixels are the first of `planes` planes. ATTACHED says whether the
// host takes it; a buffer it does not take is drawn into one it does. DETACH: the window uses the
// buffer no more.
#define DESKTOP_BRIDGE_MOST_PLANES 4u
typedef struct desktop_bridge_attach {
  uint32_t window;
  uint32_t buffer;
  uint32_t resource;
  uint32_t format;
  uint32_t width;
  uint32_t height;
  uint32_t planes;
  uint32_t reserved;
  uint64_t modifier;
  uint32_t offsets[DESKTOP_BRIDGE_MOST_PLANES];
  uint32_t strides[DESKTOP_BRIDGE_MOST_PLANES];
} desktop_bridge_attach;

typedef struct desktop_bridge_buffer {
  uint32_t window;
  uint32_t buffer;
} desktop_bridge_buffer;

typedef struct desktop_bridge_attached {
  uint32_t window;
  uint32_t buffer;
  uint32_t taken;
} desktop_bridge_attached;

// COMMIT: shows the window's picture, or with `buffer`, an attached buffer, whose memory is
// finished, as drawn for `generation` at `scale`, `width` by `height` pixels. `rectangles`
// desktop_bridge_rectangles follow, what changed since the last commit, or none for all of it.
typedef struct desktop_bridge_commit {
  uint32_t window;
  uint32_t sequence;
  uint32_t buffer;
  uint32_t generation;
  uint32_t width;
  uint32_t height;
  uint32_t scale;
  uint32_t rectangles;
} desktop_bridge_commit;

// The most rectangles a COMMIT has; more become the one that bounds them.
#define DESKTOP_BRIDGE_MOST_RECTANGLES 32u

// DONE: the commit `sequence` is on the screen, or with `shown` zero, is not and will not be, since
// the window was configured again. The window can be drawn again. `released` identifiers of
// attached buffers follow, which the host has stopped reading, or never will have read: the
// commit's own is among them if it is not shown.
typedef struct desktop_bridge_done {
  uint32_t window;
  uint32_t sequence;
  uint32_t shown;
  uint32_t released;
} desktop_bridge_done;

// CURSOR_PICTURE: the cursor over the window, `width` by `height` pixels that follow as PIXELS's
// do, the color premultiplied, with its hotspot in its own pixels, `scale` of which make a logical
// unit. No pixels hide it. CURSOR_NAME: the cursor of the host's with the name that follows, or the
// arrow.
typedef struct desktop_bridge_cursor {
  uint32_t window;
  uint32_t width;
  uint32_t height;
  uint32_t hotspot_x;
  uint32_t hotspot_y;
  uint32_t scale;
} desktop_bridge_cursor;

// INPUT: what a person did in the window, or what became of it.
enum desktop_bridge_input_kind {
  // A key went down or up: `code` is Linux's key code, and `on` whether it is down.
  DESKTOP_BRIDGE_KEY = 1,
  // The pointer moved to `x`, `y`, or came in there, or left.
  DESKTOP_BRIDGE_MOTION = 2,
  DESKTOP_BRIDGE_LEAVE = 3,
  // A button went down or up at `x`, `y`: `code` is Linux's button code.
  DESKTOP_BRIDGE_BUTTON = 4,
  // The wheel turned, or fingers scrolled: `x` right and `y` up, in 120ths of a wheel's detent, and
  // `code` one of desktop_bridge_scroll.
  DESKTOP_BRIDGE_SCROLL = 5,
  // A captured pointer moved by `x`, `y`, in its own counts.
  DESKTOP_BRIDGE_RELATIVE = 6,
  // The window has the keyboard's focus, or lost it.
  DESKTOP_BRIDGE_FOCUS = 7,
  // The window is on the screen, or went off it.
  DESKTOP_BRIDGE_SHOWN = 8,
  // A person asked for it to close.
  DESKTOP_BRIDGE_ASKED_TO_CLOSE = 9,
  // Keys and buttons may have been missed: none is down.
  DESKTOP_BRIDGE_RESET = 10,
  // The pointer, or the keyboard, is captured, or no longer.
  DESKTOP_BRIDGE_POINTER_CAPTURED = 11,
  DESKTOP_BRIDGE_KEYBOARD_CAPTURED = 12,
  // A drag came over the window or moved in it, at `x`, `y`, offering the actions in `code`; left
  // it; or was dropped with the action in `code`. FORMATS comes before the first.
  DESKTOP_BRIDGE_DRAG_MOTION = 13,
  DESKTOP_BRIDGE_DRAG_LEAVE = 14,
  DESKTOP_BRIDGE_DROP = 15,
  // The drag that came from this window ended with the action in `code`, or none.
  DESKTOP_BRIDGE_DRAG_ENDED = 16,
};

// INSERT: text for the window that no key typed, such as an emoji, which the program puts where a
// person is typing. A desktop_bridge_window, after which at most DESKTOP_BRIDGE_MOST_INSERTION
// bytes of UTF-8 follow, with no control character.
#define DESKTOP_BRIDGE_MOST_INSERTION 1024u

// CARET: where the caret is that such text goes to, in the window's content, as the program says of
// the field a person is in, or a width and height of zero where none takes text. A window has none
// until the bridge says so.
typedef struct desktop_bridge_caret {
  uint32_t window;
  int32_t x;
  int32_t y;
  uint32_t width;
  uint32_t height;
} desktop_bridge_caret;

enum desktop_bridge_scroll {
  DESKTOP_BRIDGE_WHEEL = 0,
  DESKTOP_BRIDGE_FINGERS = 1,
  // The fingers lifted, or what they set moving stopped.
  DESKTOP_BRIDGE_SCROLL_ENDED = 2,
};

// INPUT's flags: Caps Lock is on.
#define DESKTOP_BRIDGE_CAPS_LOCK (1u << 0)

typedef struct desktop_bridge_input {
  uint32_t window;
  uint32_t kind;
  uint32_t code;
  uint32_t on;
  int32_t x;
  int32_t y;
  uint32_t flags;
  // Where `x`, `y` is the pointer's position, its pixel in the window.
  int32_t pixel_x;
  int32_t pixel_y;
} desktop_bridge_input;

// The actions of a drag, as window/drag.h's bits.
#define DESKTOP_BRIDGE_COPYING (1u << 0)
#define DESKTOP_BRIDGE_MOVING (1u << 1)
#define DESKTOP_BRIDGE_LINKING (1u << 2)

// ITEM: begins one form of what is copied or dragged, whose format, a MIME type, follows;
// ITEM_DATA: more of its bytes, which follow. COPY: the clipboard holds the items since the last
// COPY or DRAG, or nothing if there are none. DRAG: they are dragged out of the window, which the
// left button went down in, under `icon`, a window's number, not yet used, that COMMIT then draws,
// `width` by `height`, or zero for none.
typedef struct desktop_bridge_copy {
  uint32_t window;
  // Shown nowhere and kept in no history: a password.
  uint32_t secret;
} desktop_bridge_copy;

typedef struct desktop_bridge_drag {
  uint32_t window;
  uint32_t actions;
  uint32_t icon;
  uint32_t width;
  uint32_t height;
  uint32_t hotspot_x;
  uint32_t hotspot_y;
} desktop_bridge_drag;

// ACCEPT_DRAG: the one action a drop would take now, or none. CANCEL_DRAG names the window the drag
// came from, and has no action.
typedef struct desktop_bridge_accept {
  uint32_t window;
  uint32_t action;
} desktop_bridge_accept;

// What FORMATS and READ are about.
enum desktop_bridge_source {
  DESKTOP_BRIDGE_CLIPBOARD = 0,
  DESKTOP_BRIDGE_DRAGGED = 1,
};

// FORMATS: what the host's clipboard, or the drag over a window, holds: its formats follow, each
// ended by a zero byte.
typedef struct desktop_bridge_formats {
  uint32_t source;
} desktop_bridge_formats;

// READ: asks for it in the format that follows, through `window`. DATA: the answer's bytes follow,
// in as many messages as they take, the last with `last`.
typedef struct desktop_bridge_read {
  uint32_t request;
  uint32_t source;
  uint32_t window;
} desktop_bridge_read;

typedef struct desktop_bridge_data {
  uint32_t request;
  uint32_t last;
} desktop_bridge_data;

// HOLD: a program asks for the screen to stay on, as a film does, or asks no more.
typedef struct desktop_bridge_hold {
  uint32_t on;
} desktop_bridge_hold;

// OPEN_LINK: opens the address or path that follows with the host's own program for it. `window` is
// the one it came from, or zero.
typedef desktop_bridge_window desktop_bridge_open_link;

// CHOOSE: asks for a file with the host's dialog, over `window`, or the window with the focus for
// zero. The strings follow, each ended by a zero byte: the dialog's title, the name to save as, the
// folder to begin in, then for each kind of file offered, its name, its suffixes, as ".png", and
// MIME types, as "image/png" or "image/*", and an empty string. CHOSEN: the paths chosen follow,
// each ended by a zero byte, or none. The files can be used in Linux, at those paths, by the time
// it is sent. CANCEL_CHOOSE: the program no longer asks.
#define DESKTOP_BRIDGE_CHOOSE_SAVE (1u << 0)
#define DESKTOP_BRIDGE_CHOOSE_MANY (1u << 1)
#define DESKTOP_BRIDGE_CHOOSE_FOLDER (1u << 2)
typedef struct desktop_bridge_choose {
  uint32_t request;
  uint32_t window;
  uint32_t flags;
} desktop_bridge_choose;

typedef struct desktop_bridge_chosen {
  uint32_t request;
} desktop_bridge_chosen;

// STATUS: what a program's notifications come to, in place of what the last STATUS said, which the
// host shows as the status (services/status.md) of the program's window, or of its tray icon while
// it has no window: `window` or `item` says which, and the other is 0. The strings follow, each
// ended by a zero byte: the title and the text of the one it is about, then for each button of its,
// a name of lower-case letters, digits and hyphens, and what it says. With
// DESKTOP_BRIDGE_STATUS_NEW it is the newest, and `others` is how many more there are. A window of
// the kind DESKTOP_BRIDGE_WINDOW has a status, and no other.
enum desktop_bridge_status_state {
  DESKTOP_BRIDGE_STATUS_NONE = 0,
  DESKTOP_BRIDGE_STATUS_NEW = 1,
  // It interrupts a person.
  DESKTOP_BRIDGE_STATUS_CRITICAL = 2,
};

// What one that interrupts is.
enum desktop_bridge_status_kind {
  DESKTOP_BRIDGE_STATUS_OTHER = 0,
  DESKTOP_BRIDGE_STATUS_CALL = 1,
  DESKTOP_BRIDGE_STATUS_ALARM = 2,
};

typedef struct desktop_bridge_status {
  uint32_t window;
  uint32_t item;
  uint32_t state;
  uint32_t kind;
  uint32_t others;
} desktop_bridge_status;

// ANSWERED: what a person did about the status of the window or the tray icon. The name of the
// button pressed follows.
enum desktop_bridge_answer {
  // They looked at the window, or opened the icon's menu, which ended a new one, or they were
  // looking already.
  DESKTOP_BRIDGE_ANSWER_SEEN = 1,
  // They chose it, which brings the window forward.
  DESKTOP_BRIDGE_ANSWER_CHOSEN = 2,
  // They pressed a button of one that interrupts, after which the program may bring one window
  // forward.
  DESKTOP_BRIDGE_ANSWER_PRESSED = 3,
  // They dismissed one that interrupts, which ended it.
  DESKTOP_BRIDGE_ANSWER_DISMISSED = 4,
};

typedef struct desktop_bridge_answered {
  uint32_t window;
  uint32_t item;
  uint32_t answer;
} desktop_bridge_answered;

// TRAY: a program's tray icon, under a number of the bridge's, new or as it now is, which the host
// has on its bar as an item (library/bar/README.md). Its picture follows, `side` pixels square and
// at most DESKTOP_BRIDGE_MOST_TRAY_SIDE, each pixel 0xAARRGGBB and premultiplied; with a `side` of
// 0 it is the application's icon. Then strings, each ended by a zero byte: its title, its tooltip,
// and the names its application may have, the likeliest first.
#define DESKTOP_BRIDGE_MOST_TRAY_SIDE 48u

enum desktop_bridge_tray_flag {
  // The program would have it seen.
  DESKTOP_BRIDGE_TRAY_SHOWN = 1,
  // It opens the menu of the last TRAY_MENU, and is otherwise itself pressed.
  DESKTOP_BRIDGE_TRAY_HAS_MENU = 2,
};

typedef struct desktop_bridge_tray {
  uint32_t item;
  uint32_t flags;
  uint32_t side;
} desktop_bridge_tray;

// TRAY_MENU: all the rows of a tray icon's menus, in place of those it had, each a
// desktop_bridge_tray_row and then its label. TRAY_GONE: the program has taken the icon away.
typedef struct desktop_bridge_tray_item {
  uint32_t item;
} desktop_bridge_tray_item;

enum desktop_bridge_row_flag {
  DESKTOP_BRIDGE_ROW_SEPARATOR = 1,
  // It opens the menu whose rows have its number as their `menu`.
  DESKTOP_BRIDGE_ROW_MENU = 2,
  // It is one of a few choices, rather than a switch, where it is on.
  DESKTOP_BRIDGE_ROW_RADIO = 4,
  DESKTOP_BRIDGE_ROW_DISABLED = 8,
  DESKTOP_BRIDGE_ROW_ON = 16,
};

typedef struct desktop_bridge_tray_row {
  // The row that opens the menu this one is in, or 0 for the icon's own.
  int32_t menu;
  int32_t row;
  uint32_t flags;
  // The bytes of its label, which follow.
  uint32_t length;
} desktop_bridge_tray_row;

// TRAY_USED: a person used a tray icon, after which its program may bring one window forward, but
// for opening a menu.
enum desktop_bridge_tray_use {
  // They pressed one without a menu.
  DESKTOP_BRIDGE_TRAY_PRESSED = 1,
  // They opened the menu of the row `row`, or with 0, the icon's own.
  DESKTOP_BRIDGE_TRAY_OPENED = 2,
  // They chose the row `row`.
  DESKTOP_BRIDGE_TRAY_CHOSEN = 3,
};

typedef struct desktop_bridge_tray_used {
  uint32_t item;
  uint32_t use;
  int32_t row;
} desktop_bridge_tray_used;

#ifdef __cplusplus
}
#endif
