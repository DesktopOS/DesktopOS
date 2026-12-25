/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Linux program with a window
 *   Desktop Test Suite
 **********************************************************/

// Runs in Linux in a virtual machine and opens a window as any program there does, speaking Wayland
// to the window bridge (services/vms/bridge.md). It draws in shared memory. Built for Linux with no
// C library. testLinuxWindow in ../guests.cpp runs it, and tools/drive/linux.json.
//
//   windowtest [TITLE [NOTIFICATION]]
//
// It prints "shown WIDTHxHEIGHT" once the window's first frame is shown, and "closed" and ends when
// it is asked to close. Given NOTIFICATION, it sends a critical one of that title and a button on
// the message bus once the window is shown, and prints "pressed" and the button's key once a person
// has pressed it.
//
// The window is a checkerboard with a border that touches its edges. It shows a square for each key
// pressed, whose color is the key's, and a press of a pointer button opens a popup at the pointer
// or closes the one that is open. The popup asks for no grab, and closes if the window loses the
// keyboard, as a menu of Chromium's does.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "linux.h"

enum {
  kUnixSocket = 1,
  kStream = 1,
  kSocketLevel = 1,
  kRights = 1,

  // Wayland's requests and events, by the interface each is of.
  kDisplay = 1,
  kDisplayGetRegistry = 1,
  kDisplayError = 0,
  kRegistryBind = 0,
  kRegistryGlobal = 0,
  kCompositorCreateSurface = 0,
  kShmCreatePool = 0,
  kPoolCreateBuffer = 0,
  kPoolDestroy = 1,
  kBufferDestroy = 0,
  kBufferRelease = 0,
  kSurfaceDestroy = 0,
  kSurfaceAttach = 1,
  kSurfaceDamage = 2,
  kSurfaceFrame = 3,
  kSurfaceCommit = 6,
  kSeatGetPointer = 0,
  kSeatGetKeyboard = 1,
  kSeatCapabilities = 0,
  kPointerEnter = 0,
  kPointerMotion = 2,
  kPointerButton = 3,
  kKeyboardLeave = 2,
  kKeyboardKey = 3,
  kShellCreatePositioner = 1,
  kShellGetSurface = 2,
  kShellPong = 3,
  kShellPing = 0,
  kShellSurfaceDestroy = 0,
  kShellSurfaceGetToplevel = 1,
  kShellSurfaceGetPopup = 2,
  kShellSurfaceAcknowledge = 4,
  kShellSurfaceConfigure = 0,
  kToplevelSetTitle = 2,
  kToplevelSetApplication = 3,
  kToplevelConfigure = 0,
  kToplevelClose = 1,
  kPositionerDestroy = 0,
  kPositionerSetSize = 1,
  kPositionerSetAnchorRectangle = 2,
  kPositionerSetAnchor = 3,
  kPositionerSetGravity = 4,
  kPositionerSetAdjustment = 5,
  kBottomRight = 8,
  kSlide = 3,
  kPopupDestroy = 0,
  kPopupDone = 1,
  kOpaqueFormat = 1,

  kMostKeys = 32,
  kCell = 32,
};

struct Vector {
  void *base;
  size_t length;
};

struct Message {
  void *name;
  uint32_t nameLength;
  struct Vector *vectors;
  size_t vectorCount;
  void *control;
  size_t controlLength;
  uint32_t flags;
};

// One descriptor passed with a message.
struct Passed {
  size_t length;
  int32_t level, type;
  int32_t file;
  int32_t padding;
};

struct Surface {
  uint32_t surface, shell, role;
  int width, height;
  bool drawn;
};

static int connection;
static uint32_t lastObject = 2;
static uint32_t compositor, shared, shell, seat, pointer, keyboard;
static struct Surface window = {.width = 480, .height = 320};
static struct Surface popup;
static uint32_t frame;
static uint32_t keys[kMostKeys];
static size_t keyCount;
static int32_t pointerX, pointerY;
static char **environment;
static const char *notification;

// The request being written.
static uint32_t words[256];
static size_t count;

static void begin(uint32_t object, uint32_t request) {
  words[0] = object;
  words[1] = request;
  count = 2;
}

static void add(uint32_t value) { words[count++] = value; }

static uint32_t addNew(void) {
  add(++lastObject);
  return lastObject;
}

static size_t lengthOf(const char *text) {
  size_t length = 0;
  while (text[length]) {
    ++length;
  }
  return length;
}

static void addText(const char *text) {
  size_t length = lengthOf(text) + 1;
  size_t padded = (length + 3) / 4;
  if (count + 1 + padded > sizeof(words) / sizeof(*words)) {
    fail("a text is too long", (long)length);
  }
  add((uint32_t)length);
  words[count + padded - 1] = 0;
  memcpy(&words[count], text, length);
  count += padded;
}

// Sends the request, with `file` unless it is negative.
static void end(int file) {
  words[1] |= (uint32_t)(count * 4) << 16;
  struct Vector vector = {words, count * 4};
  struct Passed passed = {offsetof(struct Passed, padding), kSocketLevel, kRights, file, 0};
  struct Message message = {.vectors = &vector, .vectorCount = 1};
  if (file >= 0) {
    message.control = &passed;
    message.controlLength = sizeof(passed);
  }
  long sent = call(kSendMessage, connection, (long)&message, 0, 0, 0, 0);
  if (sent != (long)(count * 4)) {
    fail("sending a request", sent);
  }
}

static uint32_t colorOf(uint32_t key) {
  static const uint32_t colors[] = {0x00e6194b, 0x003cb44b, 0x00ffe119, 0x004363d8,
                                    0x00f58231, 0x00911eb4, 0x0046f0f0, 0x00f032e6};
  return colors[key % (sizeof(colors) / sizeof(*colors))];
}

static uint32_t pixel(const struct Surface *of, int x, int y) {
  if (x < 2 || y < 2 || x >= of->width - 2 || y >= of->height - 2) {
    return 0x00c02020;
  }
  if (of == &popup) {
    return 0x00ffffd0;
  }
  int column = (x - kCell) / kCell, row = (y - kCell) / kCell;
  size_t key = (size_t)(row / 2 * 8 + column / 2);
  if (x >= kCell && y >= kCell && column < 16 && !(column % 2) && !(row % 2) && key < keyCount) {
    return colorOf(keys[key]);
  }
  return ((x / kCell + y / kCell) % 2) ? 0x00d8e4f0 : 0x00f4f8fc;
}

// Draws a surface in a buffer of its own, which Wayland says when to let go of.
static void draw(struct Surface *on) {
  size_t stride = (size_t)on->width * 4, size = stride * (size_t)on->height;
  long file = call(kMemoryFile, (long)"window", 1, 0, 0, 0, 0);
  long status = file < 0 ? file : call(kTruncate, file, (long)size, 0, 0, 0, 0);
  long memory =
      status < 0 ? status : call(kMmap, 0, (long)size, kProtectReadWrite, kMapShared, file, 0);
  if (memory < 0 && memory > -4096) {
    fail("making a buffer", memory);
  }
  uint32_t *pixels = (uint32_t *)memory;
  for (int y = 0; y < on->height; ++y) {
    for (int x = 0; x < on->width; ++x) {
      *pixels++ = pixel(on, x, y);
    }
  }
  call(kMunmap, memory, (long)size, 0, 0, 0, 0);

  begin(shared, kShmCreatePool);
  uint32_t pool = addNew();
  add((uint32_t)size);
  end((int)file);
  call(kClose, file, 0, 0, 0, 0, 0);
  begin(pool, kPoolCreateBuffer);
  uint32_t buffer = addNew();
  add(0);
  add((uint32_t)on->width);
  add((uint32_t)on->height);
  add((uint32_t)stride);
  add(kOpaqueFormat);
  end(-1);
  begin(pool, kPoolDestroy);
  end(-1);
  begin(on->surface, kSurfaceAttach);
  add(buffer);
  add(0);
  add(0);
  end(-1);
  begin(on->surface, kSurfaceDamage);
  add(0);
  add(0);
  add((uint32_t)on->width);
  add((uint32_t)on->height);
  end(-1);
  if (on == &window && !on->drawn) {
    begin(on->surface, kSurfaceFrame);
    frame = addNew();
    end(-1);
  }
  begin(on->surface, kSurfaceCommit);
  end(-1);
  on->drawn = true;
}

static void makeSurface(struct Surface *into) {
  begin(compositor, kCompositorCreateSurface);
  into->surface = addNew();
  end(-1);
  begin(shell, kShellGetSurface);
  into->shell = addNew();
  add(into->surface);
  end(-1);
}

static void openWindow(const char *title) {
  makeSurface(&window);
  begin(window.shell, kShellSurfaceGetToplevel);
  window.role = addNew();
  end(-1);
  begin(window.role, kToplevelSetTitle);
  addText(title);
  end(-1);
  begin(window.role, kToplevelSetApplication);
  addText("windowtest");
  end(-1);
  begin(window.surface, kSurfaceCommit);
  end(-1);
}

static void closePopup(void) {
  begin(popup.role, kPopupDestroy);
  end(-1);
  begin(popup.shell, kShellSurfaceDestroy);
  end(-1);
  begin(popup.surface, kSurfaceDestroy);
  end(-1);
  popup = (struct Surface){};
}

static void openPopup(void) {
  popup.width = 160;
  popup.height = 96;
  begin(shell, kShellCreatePositioner);
  uint32_t positioner = addNew();
  end(-1);
  begin(positioner, kPositionerSetSize);
  add((uint32_t)popup.width);
  add((uint32_t)popup.height);
  end(-1);
  begin(positioner, kPositionerSetAnchorRectangle);
  add((uint32_t)pointerX);
  add((uint32_t)pointerY);
  add(1);
  add(1);
  end(-1);
  begin(positioner, kPositionerSetAnchor);
  add(kBottomRight);
  end(-1);
  begin(positioner, kPositionerSetGravity);
  add(kBottomRight);
  end(-1);
  begin(positioner, kPositionerSetAdjustment);
  add(kSlide);
  end(-1);
  makeSurface(&popup);
  begin(popup.shell, kShellSurfaceGetPopup);
  popup.role = addNew();
  add(window.shell);
  add(positioner);
  end(-1);
  begin(positioner, kPositionerDestroy);
  end(-1);
  begin(popup.surface, kSurfaceCommit);
  end(-1);
}

static bool same(const char *a, const char *b) {
  while (*a && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

static uint32_t bind(const uint32_t *global, uint32_t version) {
  begin(kDisplay + 1, kRegistryBind);
  add(global[0]);
  addText((const char *)&global[2]);
  add(version);
  uint32_t made = addNew();
  end(-1);
  return made;
}

static void sayNumber(int number) {
  char digits[12];
  size_t at = sizeof(digits);
  digits[--at] = 0;
  do {
    digits[--at] = (char)('0' + number % 10);
    number /= 10;
  } while (number);
  say(digits + at);
}

static void sayShown(void) {
  say("shown ");
  sayNumber(window.width);
  say("x");
  sayNumber(window.height);
  say("\n");
}

static const char *variable(char **environment, const char *name) {
  for (; *environment; ++environment) {
    const char *each = *environment;
    size_t at = 0;
    while (name[at] && each[at] == name[at]) {
      ++at;
    }
    if (!name[at] && each[at] == '=') {
      return &each[at + 1];
    }
  }
  fail(name, 0);
}

// Connects to a socket in the directory Linux's sockets are in.
static int connectTo(const char *name) {
  struct {
    uint16_t family;
    char path[108];
  } address = {kUnixSocket, {}};
  const char *parts[] = {variable(environment, "XDG_RUNTIME_DIR"), "/", name};
  size_t at = 0;
  for (size_t part = 0; part < 3; ++part) {
    size_t length = lengthOf(parts[part]);
    if (at + length >= sizeof(address.path)) {
      fail("the socket's path is too long", (long)length);
    }
    memcpy(&address.path[at], parts[part], length);
    at += length;
  }
  long made = call(kSocket, kUnixSocket, kStream, 0, 0, 0, 0);
  long status = made < 0 ? made : call(kConnect, made, (long)&address, sizeof(address), 0, 0, 0);
  if (status < 0) {
    fail(name, status);
  }
  return (int)made;
}

// The message bus, whose messages are a header, padded to 8 bytes, and a body. Each value in one is
// aligned to its size.

static uint8_t text[1024];
static size_t written;

static void align(size_t to) {
  while (written % to) {
    text[written++] = 0;
  }
}

static void putNumber(uint32_t value) {
  align(4);
  memcpy(&text[written], &value, sizeof(value));
  written += sizeof(value);
}

static void putText(const char *value) {
  size_t length = lengthOf(value);
  putNumber((uint32_t)length);
  if (written + length >= sizeof(text) / 2) {
    fail("a message is too long", (long)length);
  }
  memcpy(&text[written], value, length + 1);
  written += length + 1;
}

static void putType(const char *value) {
  size_t length = lengthOf(value);
  text[written++] = (uint8_t)length;
  memcpy(&text[written], value, length + 1);
  written += length + 1;
}

// Begins an array of values aligned to `to`, whose length goes where this returns.
static size_t beginArray(size_t to) {
  putNumber(0);
  size_t array = written - sizeof(uint32_t);
  align(to);
  return array;
}

static void endArray(size_t array, size_t to) {
  size_t from = (array + sizeof(uint32_t) + to - 1) / to * to;
  uint32_t size = (uint32_t)(written - from);
  memcpy(&text[array], &size, sizeof(size));
}

static void putField(uint8_t field, const char *type, const char *value) {
  align(8);
  text[written++] = field;
  putType(type);
  if (type[0] == 'g') {
    putType(value);
  } else {
    putText(value);
  }
}

static void putHeader(const char *path, const char *interface, const char *name, const char *type) {
  static uint32_t serial;
  written = 0;
  // Little-endian, a method's call, with no flags, of the first version of the protocol.
  memcpy(text, "l\1\0\1", 4);
  written = 4;
  putNumber(0);
  putNumber(++serial);
  size_t fields = beginArray(8);
  putField(1, "o", path);
  putField(2, "s", interface);
  putField(3, "s", name);
  putField(6, "s", interface);
  if (type[0]) {
    putField(8, "g", type);
  }
  endArray(fields, 8);
  align(8);
}

static void sendMessage(int bus, size_t body) {
  uint32_t size = (uint32_t)(written - body);
  memcpy(&text[4], &size, sizeof(size));
  long sent = call(kWrite, bus, (long)text, (long)written, 0, 0, 0);
  if (sent != (long)written) {
    fail("sending a message", sent);
  }
}

static void receive(int bus, uint8_t *into, size_t length) {
  while (length) {
    long taken = call(kRead, bus, (long)into, (long)length, 0, 0, 0);
    if (taken <= 0) {
      fail("the message bus ended", taken);
    }
    into += taken;
    length -= (size_t)taken;
  }
}

static bool holds(const uint8_t *bytes, size_t length, const char *wanted) {
  size_t size = lengthOf(wanted) + 1;
  for (size_t at = 0; at + size <= length; ++at) {
    if (same((const char *)&bytes[at], wanted)) {
      return true;
    }
  }
  return false;
}

// Sends the notification, and waits for its button to be pressed.
static void notify(void) {
  int bus = connectTo("bus");
  // As the user, whose number, 1000, is written in hexadecimal digits of its decimal ones.
  static const char greeting[] = "\0AUTH EXTERNAL 31303030\r\nBEGIN\r\n";
  call(kWrite, bus, (long)greeting, sizeof(greeting) - 1, 0, 0, 0);
  uint8_t byte = 0;
  while (byte != '\n') {
    receive(bus, &byte, 1);
  }
  putHeader("/org/freedesktop/DBus", "org.freedesktop.DBus", "Hello", "");
  sendMessage(bus, written);

  putHeader("/org/freedesktop/Notifications", "org.freedesktop.Notifications", "Notify",
            "susssasa{sv}i");
  size_t body = written;
  putText("windowtest");
  putNumber(0);
  putText("");
  putText(notification);
  putText("Is anybody there?");
  size_t actions = beginArray(4);
  putText("answer");
  putText("Answer");
  endArray(actions, 4);
  size_t hints = beginArray(8);
  putText("urgency");
  putType("y");
  text[written++] = 2;
  endArray(hints, 8);
  putNumber((uint32_t)-1);
  sendMessage(bus, body);

  static uint8_t received[4096];
  for (;;) {
    uint32_t sizes[4];
    receive(bus, received, sizeof(sizes));
    memcpy(sizes, received, sizeof(sizes));
    size_t head = (sizeof(sizes) + sizes[3] + 7) / 8 * 8;
    if (head + sizes[1] > sizeof(received)) {
      fail("a message is too long", (long)sizes[1]);
    }
    receive(bus, received + sizeof(sizes), head - sizeof(sizes) + sizes[1]);
    // An error is the third type of message, and a signal the fourth. The key follows the
    // notification's number and its own length.
    if (received[1] == 3) {
      fail("the notification was refused", 0);
    }
    if (received[1] == 4 && sizes[1] > 8 && holds(received, head, "ActionInvoked")) {
      say("pressed ");
      say((const char *)&received[head + 8]);
      say("\n");
      break;
    }
  }
  call(kClose, bus, 0, 0, 0, 0, 0);
}

// Takes an event: what `object` says, and the arguments it says it with.
static void take(uint32_t object, uint32_t event, const uint32_t *arguments) {
  if (object == kDisplay && event == kDisplayError) {
    say((const char *)&arguments[3]);
    fail(" was the error of object", arguments[0]);
  } else if (object == kDisplay + 1 && event == kRegistryGlobal) {
    const char *name = (const char *)&arguments[2];
    if (same(name, "wl_compositor")) {
      compositor = bind(arguments, 1);
    } else if (same(name, "wl_shm")) {
      shared = bind(arguments, 1);
    } else if (same(name, "xdg_wm_base")) {
      shell = bind(arguments, 1);
    } else if (same(name, "wl_seat")) {
      seat = bind(arguments, 1);
    }
  } else if (object == shell && event == kShellPing) {
    begin(shell, kShellPong);
    add(arguments[0]);
    end(-1);
  } else if (object == seat && event == kSeatCapabilities) {
    if ((arguments[0] & 1) && !pointer) {
      begin(seat, kSeatGetPointer);
      pointer = addNew();
      end(-1);
    }
    if ((arguments[0] & 2) && !keyboard) {
      begin(seat, kSeatGetKeyboard);
      keyboard = addNew();
      end(-1);
    }
  } else if (object == window.role && event == kToplevelConfigure) {
    if (arguments[0] && arguments[1]) {
      window.width = (int)arguments[0];
      window.height = (int)arguments[1];
    }
  } else if (object == window.role && event == kToplevelClose) {
    say("closed\n");
    leave(0);
  } else if (object == popup.role && event == kPopupDone) {
    closePopup();
  } else if ((object == window.shell || object == popup.shell) && event == kShellSurfaceConfigure) {
    begin(object, kShellSurfaceAcknowledge);
    add(arguments[0]);
    end(-1);
    draw(object == window.shell ? &window : &popup);
  } else if (object == pointer && (event == kPointerEnter || event == kPointerMotion)) {
    const uint32_t *place = event == kPointerEnter ? &arguments[2] : &arguments[1];
    pointerX = (int32_t)place[0] / 256;
    pointerY = (int32_t)place[1] / 256;
  } else if (object == pointer && event == kPointerButton && arguments[3]) {
    if (popup.role) {
      closePopup();
    } else {
      openPopup();
    }
  } else if (object == keyboard && event == kKeyboardLeave && popup.role) {
    closePopup();
  } else if (object == keyboard && event == kKeyboardKey && arguments[3] && keyCount < kMostKeys) {
    keys[keyCount++] = arguments[2];
    draw(&window);
  } else if (object == frame) {
    frame = 0;
    sayShown();
    if (notification) {
      notify();
    }
  }
}

[[noreturn]] void start(long *stack) {
  char **arguments = (char **)&stack[1];
  environment = &arguments[stack[0] + 1];
  connection = connectTo(variable(environment, "WAYLAND_DISPLAY"));
  const char *title = stack[0] > 1 ? arguments[1] : "Linux Window";
  notification = stack[0] > 2 ? arguments[2] : nullptr;
  begin(kDisplay, kDisplayGetRegistry);
  add(kDisplay + 1);
  end(-1);

  static uint32_t received[16384];
  size_t held = 0;
  for (;;) {
    struct Vector vector = {(uint8_t *)received + held, sizeof(received) - held};
    struct Passed passed[4];
    struct Message message = {
        .vectors = &vector, .vectorCount = 1, .control = passed, .controlLength = sizeof(passed)};
    long taken = call(kReceiveMessage, connection, (long)&message, 0, 0, 0, 0);
    if (taken <= 0) {
      fail("Wayland ended", taken);
    }
    // The keyboard's layout, which nothing here reads.
    if (message.controlLength >= sizeof(passed[0]) && passed[0].type == kRights) {
      call(kClose, passed[0].file, 0, 0, 0, 0, 0);
    }
    held += (size_t)taken;
    size_t at = 0;
    while (held - at >= 8) {
      const uint32_t *event = &received[at / 4];
      size_t length = event[1] >> 16;
      if (length < 8 || length % 4 || length > sizeof(received)) {
        fail("an event makes no sense", (long)length);
      }
      if (held - at < length) {
        break;
      }
      take(event[0], event[1] & 0xffff, &event[2]);
      at += length;
    }
    held -= at;
    memcpy(received, (uint8_t *)received + at, held);
    if (!window.surface && compositor && shared && shell && seat) {
      openWindow(title);
    }
  }
}
