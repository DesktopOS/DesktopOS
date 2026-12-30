/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The windows of Linux's programs on the host
 *   Desktop VM Manager
 **********************************************************/
#include "bridge.h"
#include "holding.h"
#include "keys.h"
#include <algorithm>
#include <base/event.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/channel.h>
#include <base/system/object.h>
#include <base/waiters.h>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <icons/cursors.h>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <text/utf8.h>
#include <utility>
#include <vector>
#include <vms/bridge.h>
#include <window.rpc.h>
#include <window/drag.h>
#include <window/insertion.h>
#include <window/window.h>

namespace desktop::vms::worker {
namespace {

// The most windows one connection has open at once, popups and drags' icons among them.
constexpr size_t kMostWindows = 512;

// How many commits back a window remembers what each changed, for a frame that was shown before.
constexpr size_t kMostChanges = 8;

// The most bytes wait for the bridge to read them. One that reads nothing and goes on asking is at
// fault.
constexpr size_t kMostOutgoing = size_t{4} * window::kMaximumClipboardBytes;

// The DRM formats of the GPU buffers windows take, by their four letters.
constexpr uint32_t fourLetters(const char (&name)[5]) {
  return static_cast<uint32_t>(name[0]) | (static_cast<uint32_t>(name[1]) << 8) |
         (static_cast<uint32_t>(name[2]) << 16) | (static_cast<uint32_t>(name[3]) << 24);
}
constexpr uint32_t kOpaquePixels = fourLetters("XR24");
constexpr uint32_t kTranslucentPixels = fourLetters("AR24");
constexpr uint32_t kTenBitPixels = fourLetters("XR30");

// A list of files, by their addresses, as Linux's programs copy and drag them, and the host's
// beside its own.
constexpr char kFileList[] = "text/uri-list";

static_assert(DESKTOP_BRIDGE_MOST_INSERTION == window::kMaximumInsertion);

// The screen Linux's programs are told of where the compositor does not say.
constexpr desktop_bridge_welcome kUnknownScreen = {DESKTOP_BRIDGE_VERSION, 1280, 800, 120, 0};

// The keys the host's standard requests are to a program in Linux. Copy, cut and paste are the
// older pair of chords rather than Control with C, X and V, which a terminal takes for its own.
constexpr uint32_t kKeyA = linuxKey(::Key::A);
constexpr uint32_t kKeyComma = linuxKey(::Key::COMMA);
constexpr uint32_t kKeyDelete = linuxKey(::Key::DELETE);
constexpr uint32_t kKeyInsert = linuxKey(::Key::INSERT);

// What fits a window's caption, of what Linux gives as a title.
std::string caption(std::string_view title) {
  std::string clean;
  for (size_t offset = 0; offset < title.size();) {
    auto character = text::next(title, offset);
    if ((character >= 0x20) && (character != 0x7f)) {
      text::append(clean, character);
    }
    if (clean.size() + 4 > window::kMaximumTitleBytes) {
      break;
    }
  }
  return clean;
}

window::PopupArea areaOf(const desktop_bridge_anchor &anchor) {
  return {anchor.x, anchor.y, anchor.width, anchor.height};
}

window::PopupPlacement placementOf(const desktop_bridge_anchor &anchor) {
  return (anchor.side == DESKTOP_BRIDGE_RIGHT)  ? window::PopupPlacement::kRight
         : (anchor.side == DESKTOP_BRIDGE_LEFT) ? window::PopupPlacement::kLeft
                                                : window::PopupPlacement::kBelow;
}

// The restore id of the window a run of the bridge numbered so.
std::string restoreId(uint64_t instance, uint32_t window) {
  char id[40];
  (void)snprintf(id, sizeof(id), "linux-%016llx-%u", static_cast<unsigned long long>(instance),
                 window);
  return id;
}

// A window of Linux's, shown in one of the host's.
struct Shown {
  Shown(base::Executor &executor, uint32_t id, uint32_t kind)
      : id(id), kind(kind), window(executor), changed(executor) {}

  // Whether it is a window or a dialog, rather than a popup or a drag's icon.
  bool framed() const { return (kind == DESKTOP_BRIDGE_WINDOW) || (kind == DESKTOP_BRIDGE_DIALOG); }

  const uint32_t id;
  const uint32_t kind;
  window::Window window;

  // The restore id of a window that is not a dialog, or empty. See services/restore.md.
  std::string restore;

  // Opened on the host; and gone, in Linux or on the host. `changed` says when either comes.
  bool opened = false;
  bool closed = false;
  base::Waiters changed;

  // How many reads of the clipboard are under way in it, and whether it is to close after them.
  unsigned reading = 0;
  bool leaving = false;

  // What Linux asked of it before it was open.
  std::vector<std::function<void()>> waiting;

  // The configuration the bridge was last told of.
  uint32_t told = 0;

  // What its pixels are, `width` by `height`, as PIXELS left them, and what each of the last
  // commits changed, the latest first.
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<uint32_t> picture;
  std::deque<std::vector<window::Rectangle>> changes;
  bool committing = false;

  // The attached buffers, by the bridge's names for them: the compositor's, zero while it is asked
  // to take the buffer or to let it go, and whether the bridge is done with it, which the
  // compositor keeps until it shows another.
  struct Attached {
    uint32_t buffer = 0;
    bool asking = true;
    bool dropped = false;
  };
  std::map<uint32_t, Attached> attached;
  // The bridge's name for the one the window shows, or zero while it shows the worker's pixels.
  uint32_t showing = 0;

  // Whether its last picture could not be shown, which is logged once for each run of them.
  bool failing = false;
};
using ShownPointer = std::shared_ptr<Shown>;

// Copies `area` of the window's picture into a frame of its size.
void copyArea(const Shown &shown, const window::Surface &surface, const window::Rectangle &area) {
  auto x = static_cast<size_t>(area.x);
  auto y = static_cast<size_t>(area.y);
  if ((x == 0) && (area.width == surface.width) &&
      (surface.stride == size_t{surface.width} * sizeof(uint32_t))) {
    memcpy(surface.rowAt(area.y), &shown.picture[y * shown.width],
           size_t{area.height} * surface.stride);
    return;
  }
  for (size_t row = y; row < y + area.height; ++row) {
    memcpy(surface.rowAt(static_cast<uint32_t>(row)) + x, &shown.picture[row * shown.width + x],
           size_t{area.width} * sizeof(uint32_t));
  }
}
} // namespace

// One connection to the bridge. The coroutines that serve it and its windows each hold it, and end
// once it has, so it lasts as long as any of them.
class Bridge::Link : public std::enable_shared_from_this<Bridge::Link> {
public:
  Link(base::Executor &executor, std::shared_ptr<Host> host, std::shared_ptr<Returning> returning,
       base::Channel channel, Appearance appearance, std::vector<uint64_t> layouts)
      : executor_(executor), host_(std::move(host)), returning_(std::move(returning)),
        channel_(std::move(channel)), appearance_(std::move(appearance)),
        layouts_(std::move(layouts)) {}

  bool asked() const { return asked_ && !ended_; }

  bool has(std::string_view id) const {
    return std::ranges::any_of(
        windows_, [&](const auto &each) { return !id.empty() && (each.second->restore == id); });
  }

  void start() {
    host_->tray.listen(
        {[held = weak_from_this()](uint32_t item, Tray::Use use, int32_t row) {
           if (auto link = held.lock()) {
             link->used(item, use, row);
           }
         },
         [held = weak_from_this()](uint32_t item, Tray::Answer answer, const std::string &name) {
           if (auto link = held.lock()) {
             link->answered(0, item,
                            (answer == Tray::Answer::kSeen)      ? DESKTOP_BRIDGE_ANSWER_SEEN
                            : (answer == Tray::Answer::kPressed) ? DESKTOP_BRIDGE_ANSWER_PRESSED
                                                                 : DESKTOP_BRIDGE_ANSWER_DISMISSED,
                            name);
           }
         }});
    executor_.spawn(read(shared_from_this()));
  }

  // Closes the connection and every window, and takes the tray icons off the bar.
  void end() {
    if (ended_) {
      return;
    }
    ended_ = true;
    outgoing_.clear();
    outgoingBytes_ = 0;
    channel_.reset();
    for (auto &[request, choosing] : std::exchange(choosing_, {})) {
      choosing->end();
    }
    for (auto &[id, shown] : std::exchange(windows_, {})) {
      shut(*shown);
    }
    host_->tray.clear();
    holding_ = false;
    hold_ = base::Event();
    if (std::exchange(framed_, 0)) {
      host_->showing(0);
    }
  }

  void setAppearance(Appearance appearance) {
    appearance_ = std::move(appearance);
    if (welcomed_) {
      sendAppearance();
    }
  }

private:
  using Self = std::shared_ptr<Link>;

  // What is sent, in order, as the channel has room.

  template <typename Structure>
  void send(desktop_bridge_type type, const Structure &structure, std::string_view rest = {}) {
    if (ended_) {
      return;
    }
    desktop_bridge_header header = {static_cast<uint32_t>(type),
                                    static_cast<uint32_t>(sizeof(structure) + rest.size())};
    std::string message;
    message.reserve(sizeof(header) + header.length);
    message.append(reinterpret_cast<const char *>(&header), sizeof(header));
    message.append(reinterpret_cast<const char *>(&structure), sizeof(structure));
    message.append(rest);
    if (outgoingBytes_ + message.size() > kMostOutgoing) {
      base::logError("Linux's window bridge does not read what it asks for.");
      end();
      return;
    }
    outgoingBytes_ += message.size();
    outgoing_.push_back(std::move(message));
    flush();
  }

  void flush() {
    while (!ended_ && !outgoing_.empty()) {
      const auto &message = outgoing_.front();
      auto error =
          base::channelWrite(channel_.handle(), message.data(), message.size(), nullptr, 0);
      if (error == SystemCallError::kNotReady) {
        if (!std::exchange(writing_, true)) {
          executor_.spawn(write(shared_from_this()));
        }
        return;
      }
      // Any other failure is the far end's going, which the reader finds.
      if (error != SystemCallError::kSuccess) {
        outgoing_.clear();
        outgoingBytes_ = 0;
        return;
      }
      outgoingBytes_ -= message.size();
      outgoing_.pop_front();
    }
  }

  static base::Task write(Self link) {
    co_await base::Awaitable(link->executor_, link->channel_.handle(),
                             kSignalWritable | kSignalPeerClosed);
    link->writing_ = false;
    link->flush();
  }

  // What is received: the connection's bytes, which come in pieces of any length.

  static base::Task read(Self link) {
    auto bytes = std::make_unique<uint8_t[]>(kMaximumRead);
    while (!link->ended_) {
      ChannelReceiveArguments arguments = {};
      arguments.bytes = bytes.get();
      arguments.size = kMaximumRead;
      arguments.mode = ChannelReadMode::kPartial;
      auto error = base::channelReceive(link->channel_.handle(), &arguments);
      if (error == SystemCallError::kNotReady) {
        co_await base::Awaitable(link->executor_, link->channel_.handle());
        continue;
      }
      if ((error != SystemCallError::kSuccess) || !arguments.size ||
          !link->receive({bytes.get(), arguments.size})) {
        break;
      }
    }
    link->end();
  }

  // Takes the messages in `bytes`, keeping the last where it is not whole. False for one that
  // makes no sense.
  bool receive(std::span<const uint8_t> bytes) {
    desktop_bridge_header header;
    while (!bytes.empty()) {
      if (partial_.empty() && (bytes.size() >= sizeof(header))) {
        memcpy(&header, bytes.data(), sizeof(header));
        auto whole = sizeof(header) + header.length;
        if (header.length > DESKTOP_BRIDGE_MOST_PAYLOAD) {
          base::logError("Linux's window bridge sent a malformed message.");
          return false;
        }
        if (bytes.size() >= whole) {
          if (!handle(header.type, bytes.subspan(sizeof(header), header.length))) {
            base::logError("Linux's window bridge sent a malformed message (%u).", header.type);
            return false;
          }
          bytes = bytes.subspan(whole);
          continue;
        }
      }
      // The header, then what it says follows it.
      auto wanted = sizeof(header);
      if (partial_.size() >= sizeof(header)) {
        memcpy(&header, partial_.data(), sizeof(header));
        wanted += header.length;
      }
      auto count = std::min(wanted - partial_.size(), bytes.size());
      partial_.insert(partial_.end(), bytes.begin(), bytes.begin() + static_cast<ptrdiff_t>(count));
      bytes = bytes.subspan(count);
      if (partial_.size() < sizeof(header)) {
        return true;
      }
      memcpy(&header, partial_.data(), sizeof(header));
      if (header.length > DESKTOP_BRIDGE_MOST_PAYLOAD) {
        base::logError("Linux's window bridge sent a malformed message.");
        return false;
      }
      if (partial_.size() == sizeof(header) + header.length) {
        auto message = std::exchange(partial_, {});
        if (!handle(header.type, std::span<const uint8_t>(message).subspan(sizeof(header)))) {
          base::logError("Linux's window bridge sent a malformed message (%u).", header.type);
          return false;
        }
      }
    }
    return true;
  }

  // Takes a message's structure off the front of its payload.
  template <typename Structure>
  static bool take(std::span<const uint8_t> &payload, Structure &into) {
    if (payload.size() < sizeof(into)) {
      return false;
    }
    memcpy(&into, payload.data(), sizeof(into));
    payload = payload.subspan(sizeof(into));
    return true;
  }

  static std::string textOf(std::span<const uint8_t> bytes) {
    return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
  }

  // The window `id` names, or null for one that has gone, whose messages are ignored.
  ShownPointer find(uint32_t id) const {
    auto found = windows_.find(id);
    return (found == windows_.end()) ? nullptr : found->second;
  }

  // Has `action` done once the window is open, in the order asked.
  template <typename Action> void once(const ShownPointer &shown, Action action) {
    if (!shown) {
      return;
    }
    if (shown->opened) {
      action();
    } else {
      shown->waiting.emplace_back(std::move(action));
    }
  }

  bool handle(uint32_t type, std::span<const uint8_t> payload) {
    if (type == DESKTOP_BRIDGE_HELLO) {
      desktop_bridge_hello hello;
      if (!take(payload, hello) || greeted_) {
        return false;
      }
      greeted_ = true;
      instance_ = hello.instance;
      if (hello.version != DESKTOP_BRIDGE_VERSION) {
        base::logError("Linux's window bridge speaks version %u, not %u.", hello.version,
                       DESKTOP_BRIDGE_VERSION);
        return false;
      }
      executor_.spawn(welcome(shared_from_this()));
      return true;
    }
    if (!greeted_) {
      return false;
    }

    auto self = shared_from_this();
    switch (type) {
    case DESKTOP_BRIDGE_ASKED:
      asked_ = true;
      host_->asked();
      return true;

    case DESKTOP_BRIDGE_OPEN: {
      desktop_bridge_open message;
      if (!take(payload, message) || !message.window || windows_.contains(message.window) ||
          (message.kind > DESKTOP_BRIDGE_TOOLTIP) || (message.title_length > payload.size()) ||
          (message.application_length > payload.size() - message.title_length)) {
        return false;
      }
      auto shown = std::make_shared<Shown>(executor_, message.window, message.kind);
      if (windows_.size() >= kMostWindows) {
        closed(*shown);
        return true;
      }
      windows_[message.window] = shown;
      if ((shown->kind == DESKTOP_BRIDGE_WINDOW) && instance_) {
        shown->restore = restoreId(instance_, message.window);
      }
      if (shown->framed()) {
        host_->showing(++framed_);
      }
      executor_.spawn(
          open(self, shown, find(message.parent), message,
               caption(textOf(payload.first(message.title_length))),
               textOf(payload.subspan(message.title_length, message.application_length))));
      return true;
    }

    case DESKTOP_BRIDGE_CLOSE: {
      desktop_bridge_window message;
      if (!take(payload, message)) {
        return false;
      }
      if (auto shown = find(message.window)) {
        // Not before what was pasted in it has been read, which the compositor lets a window with
        // the focus do: a program may close its window as soon as it has asked.
        if (shown->reading) {
          shown->leaving = true;
        } else {
          forget(*shown);
        }
      }
      return true;
    }

    case DESKTOP_BRIDGE_TITLE: {
      desktop_bridge_title message;
      if (!take(payload, message)) {
        return false;
      }
      auto shown = find(message.window);
      once(shown, [self, shown, title = caption(textOf(payload))] {
        self->executor_.spawn(retitle(shown, title));
      });
      return true;
    }

    case DESKTOP_BRIDGE_RESIZE: {
      desktop_bridge_resize message;
      if (!take(payload, message)) {
        return false;
      }
      auto shown = find(message.window);
      once(shown, [self, shown, message] {
        self->executor_.spawn(resize(self, shown, message.width, message.height));
      });
      return true;
    }

    case DESKTOP_BRIDGE_PLACE: {
      desktop_bridge_place message;
      if (!take(payload, message)) {
        return false;
      }
      auto shown = find(message.window);
      once(shown, [self, shown, message] { self->executor_.spawn(place(self, shown, message)); });
      return true;
    }

    case DESKTOP_BRIDGE_SET_FULLSCREEN: {
      desktop_bridge_switch message;
      if (!take(payload, message)) {
        return false;
      }
      auto shown = find(message.window);
      once(shown, [self, shown, message] {
        self->executor_.spawn(setFullscreen(self, shown, message.on != 0));
      });
      return true;
    }

    case DESKTOP_BRIDGE_PIXELS:
      return pixels(payload);

    case DESKTOP_BRIDGE_ATTACH: {
      desktop_bridge_attach message;
      if (!take(payload, message) || !message.buffer || !message.planes ||
          (message.planes > DESKTOP_BRIDGE_MOST_PLANES)) {
        return false;
      }
      auto shown = find(message.window);
      if (!shown) {
        return true;
      }
      if (shown->attached.contains(message.buffer)) {
        return false;
      }
      shown->attached[message.buffer] = {};
      once(shown, [self, shown, message] { self->executor_.spawn(attach(self, shown, message)); });
      return true;
    }

    case DESKTOP_BRIDGE_DETACH: {
      desktop_bridge_buffer message;
      if (!take(payload, message)) {
        return false;
      }
      if (auto shown = find(message.window)) {
        if (auto found = shown->attached.find(message.buffer); found != shown->attached.end()) {
          found->second.dropped = true;
          executor_.spawn(letGo(shown));
        }
      }
      return true;
    }

    case DESKTOP_BRIDGE_COMMIT: {
      desktop_bridge_commit message;
      if (!take(payload, message) || (message.rectangles > DESKTOP_BRIDGE_MOST_RECTANGLES) ||
          (payload.size() < message.rectangles * sizeof(desktop_bridge_rectangle))) {
        return false;
      }
      std::vector<window::Rectangle> damage;
      for (uint32_t index = 0; index < message.rectangles; ++index) {
        desktop_bridge_rectangle each;
        (void)take(payload, each);
        if (!inside(each, message.width, message.height)) {
          return false;
        }
        if (each.width && each.height) {
          damage.push_back({static_cast<int32_t>(each.x), static_cast<int32_t>(each.y), each.width,
                            each.height});
        }
      }
      // None is all of it, and only empty ones nothing.
      if (!message.rectangles) {
        damage.push_back({0, 0, message.width, message.height});
      }
      auto shown = find(message.window);
      once(shown, [self, shown, message, damage] {
        self->executor_.spawn(commit(self, shown, message, damage));
      });
      return true;
    }

    case DESKTOP_BRIDGE_CURSOR_PICTURE: {
      desktop_bridge_cursor message;
      if (!take(payload, message) || (message.width > window::kMaximumCursorSide) ||
          (message.height > window::kMaximumCursorSide) ||
          (payload.size() != size_t{message.width} * message.height * sizeof(uint32_t))) {
        return false;
      }
      auto shown = find(message.window);
      std::vector<uint32_t> picture(payload.size() / sizeof(uint32_t));
      if (!picture.empty()) {
        memcpy(picture.data(), payload.data(), payload.size());
      }
      once(shown, [self, shown, message, picture = std::move(picture)]() mutable {
        self->executor_.spawn(setCursorPicture(shown, message, std::move(picture)));
      });
      return true;
    }

    case DESKTOP_BRIDGE_CURSOR_NAME: {
      desktop_bridge_window message;
      if (!take(payload, message)) {
        return false;
      }
      auto shown = find(message.window);
      once(shown, [self, shown, name = textOf(payload)] {
        self->executor_.spawn(setCursorName(shown, name));
      });
      return true;
    }

    case DESKTOP_BRIDGE_CARET: {
      desktop_bridge_caret message;
      if (!take(payload, message)) {
        return false;
      }
      auto shown = find(message.window);
      once(shown, [self, shown, message] {
        self->executor_.spawn(
            setCaret(shown, {message.x, message.y, message.width, message.height}));
      });
      return true;
    }

    case DESKTOP_BRIDGE_CAPTURE_POINTER:
    case DESKTOP_BRIDGE_CAPTURE_KEYBOARD: {
      desktop_bridge_switch message;
      if (!take(payload, message)) {
        return false;
      }
      auto shown = find(message.window);
      once(shown, [self, shown, message, pointer = type == DESKTOP_BRIDGE_CAPTURE_POINTER] {
        self->executor_.spawn(capture(self, shown, pointer, message.on != 0));
      });
      return true;
    }

    case DESKTOP_BRIDGE_ACTIVATE: {
      desktop_bridge_window message;
      if (!take(payload, message)) {
        return false;
      }
      auto shown = find(message.window);
      once(shown, [self, shown] { self->executor_.spawn(activate(self, shown)); });
      return true;
    }

    case DESKTOP_BRIDGE_ITEM:
      items_.push_back({textOf(payload), {}});
      return true;

    case DESKTOP_BRIDGE_ITEM_DATA:
      if (items_.empty()) {
        return false;
      }
      itemBytes_ += payload.size();
      // More than the clipboard takes is refused as the copy is made, and need not be kept.
      if (itemBytes_ <= window::kMaximumClipboardBytes) {
        items_.back().data.append(reinterpret_cast<const char *>(payload.data()), payload.size());
      }
      return true;

    case DESKTOP_BRIDGE_COPY: {
      desktop_bridge_copy message;
      if (!take(payload, message)) {
        return false;
      }
      auto items = takeItems();
      if (auto shown = message.window ? find(message.window) : focused_.lock()) {
        executor_.spawn(copy(self, shown, std::move(items), message.secret != 0));
      }
      return true;
    }

    case DESKTOP_BRIDGE_DRAG: {
      desktop_bridge_drag message;
      if (!take(payload, message) || (message.icon && windows_.contains(message.icon)) ||
          (windows_.size() >= kMostWindows)) {
        return false;
      }
      ShownPointer icon;
      if (message.icon) {
        icon = std::make_shared<Shown>(executor_, message.icon, DESKTOP_BRIDGE_TOOLTIP);
        windows_[message.icon] = icon;
      }
      executor_.spawn(drag(self, find(message.window), icon, message, takeItems()));
      return true;
    }

    case DESKTOP_BRIDGE_ACCEPT_DRAG: {
      desktop_bridge_accept message;
      if (!take(payload, message)) {
        return false;
      }
      if (auto shown = find(message.window)) {
        executor_.spawn(acceptDrag(shown, static_cast<uint8_t>(message.action)));
      }
      return true;
    }

    case DESKTOP_BRIDGE_CANCEL_DRAG: {
      desktop_bridge_accept message;
      if (!take(payload, message)) {
        return false;
      }
      if (auto shown = find(message.window)) {
        executor_.spawn(cancelDrag(shown));
      }
      return true;
    }

    case DESKTOP_BRIDGE_READ: {
      desktop_bridge_read message;
      if (!take(payload, message)) {
        return false;
      }
      auto shown = message.source == DESKTOP_BRIDGE_DRAGGED ? nullptr
                   : message.window                         ? find(message.window)
                                                            : focused_.lock();
      if (shown) {
        ++shown->reading;
      }
      executor_.spawn(give(self, shown, message, textOf(payload)));
      return true;
    }

    case DESKTOP_BRIDGE_HOLD: {
      desktop_bridge_hold message;
      if (!take(payload, message)) {
        return false;
      }
      if (std::exchange(holding_, message.on != 0) != holding_) {
        executor_.spawn(hold(self));
      }
      return true;
    }

    case DESKTOP_BRIDGE_OPEN_LINK: {
      desktop_bridge_open_link message;
      if (!take(payload, message)) {
        return false;
      }
      executor_.spawn(openLink(self, textOf(payload)));
      return true;
    }

    case DESKTOP_BRIDGE_CHOOSE: {
      desktop_bridge_choose message;
      Exchange::Question question;
      if (!take(payload, message) || choosing_.contains(message.request)) {
        return false;
      }
      question.mode = (message.flags & DESKTOP_BRIDGE_CHOOSE_FOLDER) ? ::DialogMode::FOLDER
                      : (message.flags & DESKTOP_BRIDGE_CHOOSE_SAVE) ? ::DialogMode::SAVE
                                                                     : ::DialogMode::OPEN;
      if (!readQuestion(payload, question)) {
        return false;
      }
      executor_.spawn(choose(self, message.window ? find(message.window) : focused_.lock(),
                             message.request, std::move(question)));
      return true;
    }

    case DESKTOP_BRIDGE_CANCEL_CHOOSE: {
      desktop_bridge_chosen message;
      if (!take(payload, message)) {
        return false;
      }
      if (auto found = choosing_.find(message.request); found != choosing_.end()) {
        found->second->end();
      }
      return true;
    }

    case DESKTOP_BRIDGE_STATUS: {
      desktop_bridge_status message;
      std::vector<std::string> texts;
      if (!take(payload, message) || (message.state > DESKTOP_BRIDGE_STATUS_CRITICAL) ||
          (message.kind > DESKTOP_BRIDGE_STATUS_ALARM) || (message.window && message.item) ||
          !readTexts(payload, texts)) {
        return false;
      }
      if (message.item) {
        host_->tray.setStatus(message.item, statusOf(message, texts));
        return true;
      }
      auto shown = find(message.window);
      once(shown, [self, shown, status = statusOf(message, texts)] {
        self->executor_.spawn(setStatus(self, shown, status));
      });
      return true;
    }

    case DESKTOP_BRIDGE_TRAY: {
      desktop_bridge_tray message;
      Tray::Look look;
      if (!take(payload, message) || !readLook(message, payload, look)) {
        return false;
      }
      host_->tray.show(message.item, std::move(look));
      return true;
    }

    case DESKTOP_BRIDGE_TRAY_MENU: {
      desktop_bridge_tray_item message;
      std::vector<Tray::Row> rows;
      if (!take(payload, message) || !readRows(payload, rows)) {
        return false;
      }
      host_->tray.setMenus(message.item, std::move(rows));
      return true;
    }

    case DESKTOP_BRIDGE_TRAY_GONE: {
      desktop_bridge_tray_item message;
      if (!take(payload, message)) {
        return false;
      }
      host_->tray.remove(message.item);
      return true;
    }

    default:
      return false;
    }
  }

  static bool inside(const desktop_bridge_rectangle &area, uint32_t width, uint32_t height) {
    return (area.x <= width) && (area.width <= width - area.x) && (area.y <= height) &&
           (area.height <= height - area.y);
  }

  // The first output Linux's programs could be on.
  static base::Task welcome(Self link) {
    auto screen = kUnknownScreen;
    if (auto opened = co_await base::openService(link->executor_, "windows"); opened.ok()) {
      base::rpc::Client transport(link->executor_, opened.handles.service.take(),
                                  rpc::Compositor::kInterfaceId);
      transport.start();
      rpc::Compositor::Client compositor(transport);
      auto answer = co_await compositor.outputsRequest().send();
      if (answer.ok()) {
        for (auto output : answer.results().getOutputs()) {
          if (output.getInUse() && output.getWidth() && output.getHeight() && output.getScale()) {
            screen.width = output.getWidth();
            screen.height = output.getHeight();
            screen.scale = output.getScale();
            break;
          }
        }
      }
      transport.stop();
    }
    link->welcomed_ = true;
    // Linear buffers are shown wherever others are.
    std::vector<uint64_t> layouts;
    if (!link->layouts_.empty()) {
      layouts = link->layouts_;
      if (!std::ranges::contains(layouts, uint64_t{0})) {
        layouts.push_back(0);
      }
    }
    screen.modifiers = static_cast<uint32_t>(layouts.size());
    link->send(DESKTOP_BRIDGE_WELCOME, screen,
               {reinterpret_cast<const char *>(layouts.data()), layouts.size() * sizeof(uint64_t)});
    link->sendAppearance();
  }

  // The longest family name sent; one longer is sent as none, which leaves Linux's own.
  static constexpr size_t kLongestFamily = 256;

  void sendAppearance() {
    auto family = [](const std::string &name) {
      return name.size() <= kLongestFamily ? std::string_view(name) : std::string_view();
    };
    auto ui = family(appearance_.ui), monospace = family(appearance_.monospace);
    desktop_bridge_appearance appearance = {
        appearance_.dark, appearance_.uiSize, appearance_.monospaceSize,
        static_cast<uint32_t>(ui.size()), static_cast<uint32_t>(monospace.size())};
    send(DESKTOP_BRIDGE_APPEARANCE, appearance, std::string(ui) + std::string(monospace));
  }

  // Windows.

  static void shut(Shown &shown) {
    shown.closed = true;
    shown.waiting.clear();
    shown.window.stop();
    shown.changed.notify();
  }

  // Closes the window on the host, if it is still there.
  void forget(Shown &shown) {
    if (shown.closed) {
      return;
    }
    shut(shown);
    if (shown.framed() && framed_) {
      host_->showing(--framed_);
    }
    windows_.erase(shown.id);
  }

  void closed(const Shown &shown) {
    desktop_bridge_window message = {shown.id};
    send(DESKTOP_BRIDGE_CLOSED, message);
  }

  // The window has gone on the host, or was not opened there.
  void lose(Shown &shown) {
    if (!shown.closed) {
      closed(shown);
      forget(shown);
    }
  }

  // Tells the bridge of the window's configuration, if it does not know of it.
  void tell(Shown &shown, bool again = false) {
    const auto &configuration = shown.window.configuration();
    if (shown.closed || (!again && (configuration.generation == shown.told))) {
      return;
    }
    shown.told = configuration.generation;
    desktop_bridge_configure message = {shown.id,
                                        configuration.width,
                                        configuration.height,
                                        configuration.scale,
                                        configuration.generation,
                                        configuration.fullscreen ? DESKTOP_BRIDGE_FULLSCREEN : 0,
                                        configuration.refreshMillihertz};
    send(DESKTOP_BRIDGE_CONFIGURE, message);
  }

  void tellPlace(const Shown &shown, const window::PopupArea &granted) {
    desktop_bridge_placed placed = {shown.id, granted.x, granted.y, granted.width, granted.height};
    send(DESKTOP_BRIDGE_PLACED, placed);
  }

  static base::Task open(Self link, ShownPointer shown, ShownPointer parent,
                         desktop_bridge_open message, std::string title, std::string name) {
    auto &window = shown->window;
    window.setTranslucent(message.flags & DESKTOP_BRIDGE_TRANSLUCENT);
    auto opened = false;
    window::PopupArea granted;
    if (shown->kind == DESKTOP_BRIDGE_WINDOW) {
      auto entry = co_await link->host_->entry(std::move(name));
      // The window's own place, if it is asleep, or that of one its program was opened again for.
      auto place = shown->restore;
      if (auto expected = link->returning_->expected.extract(entry)) {
        place = std::move(expected.mapped());
      }
      // A program a person has just started comes forward, as the host's own does.
      if (!link->focused_.lock()) {
        (void)co_await link->host_->forward();
      }
      auto presentation =
          (message.flags & DESKTOP_BRIDGE_FULLSCREEN) ? window::Presentation::kFullscreen
          : (message.flags & DESKTOP_BRIDGE_FLOATING) ? window::Presentation::kFloating
                                                      : window::Presentation::kNormal;
      opened = co_await window.open(title.c_str(), window::Role::kTiled, presentation, 0,
                                    std::move(entry), std::move(place));
      if (opened && !shown->restore.empty()) {
        (void)co_await window.setRestore({.id = shown->restore});
      }
      // The host has a window be as its program's last was left, and a game leaves fullscreen as it
      // ends, so its next start would be in a tile.
      if (opened && (presentation == window::Presentation::kFullscreen) &&
          !window.configuration().fullscreen) {
        (void)(co_await window.setFullscreen(true) && co_await window.refreshConfiguration());
      }
      if (opened && (presentation == window::Presentation::kFloating) && message.width &&
          message.height) {
        (void)(co_await window.setSize(message.width, message.height) &&
               co_await window.refreshConfiguration());
      }
    } else {
      while (parent && !parent->opened && !parent->closed) {
        co_await parent->changed;
      }
      if (parent && !parent->closed && (shown->kind == DESKTOP_BRIDGE_DIALOG)) {
        opened = co_await parent->window.openDialog(window, title.c_str());
        if (opened && message.width && message.height) {
          (void)(co_await window.setSize(message.width, message.height) &&
                 co_await window.refreshConfiguration());
        }
      } else if (parent && !parent->closed && message.width && message.height) {
        opened = co_await parent->window.openPopup(
            window, areaOf(message.anchor), message.width, message.height, &granted,
            shown->kind == DESKTOP_BRIDGE_TOOLTIP, placementOf(message.anchor));
      }
    }

    // Closed in Linux while it opened.
    if (shown->closed) {
      window.stop();
      co_return;
    }
    if (!opened) {
      link->lose(*shown);
      co_return;
    }
    if (!shown->framed()) {
      link->tellPlace(*shown, granted);
    }
    link->serve(shown);
  }

  // Tells the bridge what becomes of an open window, and does what was asked of it as it opened.
  void serve(const ShownPointer &shown) {
    shown->opened = true;
    tell(*shown);
    executor_.spawn(follow(shared_from_this(), shown));
    executor_.spawn(listen(shared_from_this(), shown));
    shown->changed.notify();
    for (auto &action : std::exchange(shown->waiting, {})) {
      action();
    }
  }

  static base::Task follow(Self link, ShownPointer shown) {
    while (co_await shown->window.reconfigured()) {
      link->tell(*shown);
    }
    link->lose(*shown);
  }

  static base::Task retitle(ShownPointer shown, std::string title) {
    (void)co_await shown->window.setTitle(title);
  }

  static base::Task resize(Self link, ShownPointer shown, uint32_t width, uint32_t height) {
    if (width && height) {
      (void)co_await shown->window.setSize(width, height);
    }
    // Told even where it is as it was, since the program waits to hear what it got.
    (void)co_await shown->window.refreshConfiguration();
    link->tell(*shown, true);
  }

  static base::Task place(Self link, ShownPointer shown, desktop_bridge_place message) {
    window::PopupArea granted;
    if (shown->framed() || !message.width || !message.height ||
        !co_await shown->window.placePopup(areaOf(message.anchor), message.width, message.height,
                                           &granted, placementOf(message.anchor))) {
      co_return;
    }
    link->tellPlace(*shown, granted);
    (void)co_await shown->window.refreshConfiguration();
    link->tell(*shown, true);
  }

  static base::Task setFullscreen(Self link, ShownPointer shown, bool on) {
    (void)co_await shown->window.setFullscreen(on);
    (void)co_await shown->window.refreshConfiguration();
    link->tell(*shown, true);
  }

  // Brings a window forward where its program may: for a command a person is using the Terminal of,
  // or as Linux was asked to open an application, for which VmManager has the compositor allow it
  // beforehand.
  static base::Task activate(Self link, ShownPointer shown) {
    (void)co_await link->host_->forward();
    (void)co_await shown->window.activate();
  }

  // Drawing.

  bool pixels(std::span<const uint8_t> payload) {
    desktop_bridge_pixels message;
    if (!take(payload, message) || !inside(message.area, message.width, message.height) ||
        (payload.size() != size_t{message.area.width} * message.area.height * sizeof(uint32_t))) {
      return false;
    }
    auto shown = find(message.window);
    if (!shown || !shown->opened) {
      return true;
    }
    // A picture of another size than the window's now was drawn before it changed, and its commit
    // is refused.
    const auto &configuration = shown->window.configuration();
    if ((message.width != configuration.pixelWidth()) ||
        (message.height != configuration.pixelHeight())) {
      return true;
    }
    if ((shown->width != message.width) || (shown->height != message.height)) {
      shown->width = message.width;
      shown->height = message.height;
      shown->picture.assign(size_t{message.width} * message.height, 0);
      shown->changes.clear();
    }
    auto row = size_t{message.area.width} * sizeof(uint32_t);
    for (size_t line = 0; line < message.area.height; ++line) {
      memcpy(&shown->picture[(message.area.y + line) * shown->width + message.area.x],
             payload.data() + line * row, row);
    }
    return true;
  }

  static base::Task commit(Self link, ShownPointer shown, desktop_bridge_commit message,
                           std::vector<window::Rectangle> damage) {
    auto &window = shown->window;
    auto result = window::CommitResult::kReconfigured;
    if (!shown->committing && (message.generation == window.configuration().generation)) {
      shown->committing = true;
      result = co_await present(*shown, message, damage);
      shown->committing = false;
    }
    if (shown->closed) {
      co_return;
    }
    if (!window.valid()) {
      link->lose(*shown);
      co_return;
    }
    if (result == window::CommitResult::kPresented) {
      shown->showing = message.buffer;
      shown->failing = false;
      shown->changes.push_front(std::move(damage));
      if (shown->changes.size() > kMostChanges) {
        shown->changes.pop_back();
      }
    } else if (result == window::CommitResult::kFailed) {
      // Taken as shown, since drawing it again would fail again.
      if (!std::exchange(shown->failing, true)) {
        base::logWarning("A window of Linux's is not showing what is drawn in it.");
      }
      shown->changes.clear();
    }
    // What a commit refused for a new configuration read of it, follow does not hear of.
    link->tell(*shown);

    auto released = window.released();
    std::string names;
    desktop_bridge_done done = {shown->id, message.sequence,
                                result != window::CommitResult::kReconfigured, 0};
    auto dropped = false;
    for (const auto &[name, held] : shown->attached) {
      // A commit the compositor did not take leaves its buffer as free as one it has replaced.
      auto unused = (name == message.buffer) && (name != shown->showing);
      if (held.dropped) {
        dropped = true;
      } else if (unused || (held.buffer && std::ranges::contains(released, held.buffer))) {
        names.append(reinterpret_cast<const char *>(&name), sizeof(name));
        ++done.released;
      }
    }
    link->send(DESKTOP_BRIDGE_DONE, done, names);
    if (dropped) {
      link->executor_.spawn(letGo(shown));
    }
  }

  // Has the compositor take a GPU buffer of Linux's for the window, and tells the bridge whether it
  // did.
  static base::Task attach(Self link, ShownPointer shown, desktop_bridge_attach message) {
    uint32_t buffer = 0;
    auto known = (message.format == kOpaquePixels) || (message.format == kTranslucentPixels) ||
                 (message.format == kTenBitPixels);
    if (known && !link->layouts_.empty()) {
      window::GpuPixels layout;
      layout.width = message.width;
      layout.height = message.height;
      layout.offset = message.offsets[0];
      layout.stride = message.strides[0];
      layout.translucent = (message.format == kTranslucentPixels) && shown->window.translucent();
      layout.tenBits = message.format == kTenBitPixels;
      layout.modifier = message.modifier;
      for (uint32_t plane = 1; plane < message.planes; ++plane) {
        layout.planes.push_back({message.offsets[plane], message.strides[plane]});
      }
      auto memory = co_await link->host_->buffer(message.resource);
      if (memory.valid()) {
        auto error = SystemCallError::kSuccess;
        buffer = co_await shown->window.attachPixels(std::move(memory), std::move(layout), &error);
        if (!buffer) {
          base::logDebug("The compositor refused a buffer of Linux's GPU with %ld.",
                         static_cast<long>(error));
        }
      }
    }
    auto dropped = false;
    if (auto found = shown->attached.find(message.buffer); found != shown->attached.end()) {
      found->second.asking = false;
      found->second.buffer = buffer;
      dropped = found->second.dropped;
      if (!buffer) {
        shown->attached.erase(found);
      }
    }
    shown->changed.notify();
    if (!shown->closed && !dropped) {
      desktop_bridge_attached answer = {message.window, message.buffer, buffer != 0};
      link->send(DESKTOP_BRIDGE_ATTACHED, answer);
    } else if (dropped) {
      link->executor_.spawn(letGo(shown));
    }
  }

  // Has the compositor let go of the buffers the bridge is done with, but the one it shows.
  static base::Task letGo(ShownPointer shown) {
    std::vector<uint32_t> names;
    for (const auto &[name, held] : shown->attached) {
      if (held.dropped) {
        names.push_back(name);
      }
    }
    for (auto name : names) {
      auto found = shown->attached.find(name);
      if ((found == shown->attached.end()) || !found->second.buffer) {
        continue;
      }
      auto buffer = std::exchange(found->second.buffer, 0);
      if (co_await shown->window.release(buffer)) {
        shown->attached.erase(name);
      } else if (found = shown->attached.find(name); found != shown->attached.end()) {
        found->second.buffer = buffer;
      }
    }
  }

  // Shows the window's picture, or an attached buffer. kReconfigured for what the bridge is to draw
  // again.
  static base::Async<window::CommitResult> present(Shown &shown,
                                                   const desktop_bridge_commit &message,
                                                   const std::vector<window::Rectangle> &damage) {
    auto &window = shown.window;
    if (message.buffer) {
      // Sent before the bridge hears whether the buffer was taken.
      auto found = shown.attached.find(message.buffer);
      while ((found != shown.attached.end()) && found->second.asking && !shown.closed) {
        co_await shown.changed;
        found = shown.attached.find(message.buffer);
      }
      if (shown.closed || (found == shown.attached.end()) || !found->second.buffer ||
          (window.configuration().generation != message.generation)) {
        co_return window::CommitResult::kReconfigured;
      }
      co_return co_await window.commit(found->second.buffer, damage.data(), damage.size());
    }
    auto frame = co_await window.acquire();
    if (!frame.valid()) {
      co_return window::CommitResult::kFailed;
    }
    auto surface = frame.surface();
    if (frame.configuration().generation != message.generation) {
      co_return window::CommitResult::kReconfigured;
    }
    if ((surface.width != message.width) || (surface.height != message.height) ||
        (shown.width != message.width) || (shown.height != message.height)) {
      co_return window::CommitResult::kFailed;
    }

    // What has changed since the frame's memory was last shown, or all of it.
    auto age = frame.age();
    if (!age || (age - 1 > shown.changes.size())) {
      copyArea(shown, surface, {0, 0, shown.width, shown.height});
    } else {
      for (const auto &area : damage) {
        copyArea(shown, surface, area);
      }
      for (size_t index = 0; index + 1 < age; ++index) {
        for (const auto &area : shown.changes[index]) {
          copyArea(shown, surface, area);
        }
      }
    }
    co_return co_await window.commit(std::move(frame), damage.data(), damage.size());
  }

  // Input.

  void sendInput(const Shown &shown, uint32_t kind, uint32_t code = 0, bool on = false,
                 int32_t x = 0, int32_t y = 0) {
    desktop_bridge_input input = {
        shown.id, kind, code, on, x, y, capsLock_ ? DESKTOP_BRIDGE_CAPS_LOCK : 0, 0, 0};
    send(DESKTOP_BRIDGE_INPUT, input);
  }

  // The same, at the pointer's position.
  void sendPointer(const Shown &shown, uint32_t kind, const window::Event &event, uint32_t code = 0,
                   bool on = false) {
    auto scale = shown.window.configuration().scale;
    desktop_bridge_input input = {shown.id,
                                  kind,
                                  code,
                                  on,
                                  event.x,
                                  event.y,
                                  capsLock_ ? DESKTOP_BRIDGE_CAPS_LOCK : 0,
                                  window::pixelsAt(event.x, scale) + event.pastX,
                                  window::pixelsAt(event.y, scale) + event.pastY};
    send(DESKTOP_BRIDGE_INPUT, input);
  }

  // Types a key with Control, with Shift, or with both, as the host's requests are keys in Linux.
  void chord(const Shown &shown, uint32_t code, bool control, bool shift) {
    if (!code) {
      return;
    }
    if (control) {
      sendInput(shown, DESKTOP_BRIDGE_KEY, kLinuxLeftControl, true);
    }
    if (shift) {
      sendInput(shown, DESKTOP_BRIDGE_KEY, kLinuxLeftShift, true);
    }
    sendInput(shown, DESKTOP_BRIDGE_KEY, code, true);
    sendInput(shown, DESKTOP_BRIDGE_KEY, code, false);
    if (shift) {
      sendInput(shown, DESKTOP_BRIDGE_KEY, kLinuxLeftShift, false);
    }
    if (control) {
      sendInput(shown, DESKTOP_BRIDGE_KEY, kLinuxLeftControl, false);
    }
  }

  static base::Task listen(Self link, ShownPointer shown) {
    std::vector<window::Event> events;
    while (co_await shown->window.input(events)) {
      for (const auto &event : events) {
        // Linux is told of the clipboard first, as a program may paste as soon as it has the focus.
        // A popup takes the focus from its window, which knows of it.
        if ((event.kind == window::Input::kClipboardChanged) ||
            ((event.kind == window::Input::kFocused) && shown->framed())) {
          (void)co_await offerClipboard(link, shown);
        }
        link->pass(shown, event);
      }
    }
    link->lose(*shown);
  }

  void pass(const ShownPointer &shown, const window::Event &event) {
    switch (event.kind) {
    case window::Input::kKey: {
      auto key = static_cast<::Key>(event.key);
      auto action = static_cast<::KeyAction>(event.keyAction);
      auto down = action != ::KeyAction::RELEASE;
      if ((key == ::Key::LEFT_SHIFT) || (key == ::Key::RIGHT_SHIFT)) {
        shift_ = down;
      }
      // The compositor keeps Caps Lock, and a letter's case says whether it is on.
      if ((event.text.size() == 1) && isalpha(static_cast<unsigned char>(event.text[0]))) {
        capsLock_ = (isupper(static_cast<unsigned char>(event.text[0])) != 0) != shift_;
      }
      // Programs in Linux repeat keys themselves.
      if (auto code = linuxKey(key); code && (action != ::KeyAction::REPEAT)) {
        sendInput(*shown, DESKTOP_BRIDGE_KEY, code, down);
      }
      break;
    }
    case window::Input::kEnter:
    case window::Input::kMotion:
      sendPointer(*shown, DESKTOP_BRIDGE_MOTION, event);
      break;
    case window::Input::kLeave:
      sendInput(*shown, DESKTOP_BRIDGE_LEAVE);
      break;
    case window::Input::kButton:
      if (auto code = linuxButton(static_cast<::Button>(event.button))) {
        sendPointer(*shown, DESKTOP_BRIDGE_BUTTON, event, code,
                    static_cast<::ButtonAction>(event.buttonAction) == ::ButtonAction::PRESS);
      }
      break;
    case window::Input::kScroll:
      scroll(*shown, event);
      break;
    case window::Input::kRelativeMotion:
      sendInput(*shown, DESKTOP_BRIDGE_RELATIVE, 0, false, event.dx, event.dy);
      break;
    case window::Input::kFocused:
      focused_ = shown;
      shift_ = false;
      sendInput(*shown, DESKTOP_BRIDGE_FOCUS, 0, true);
      break;
    case window::Input::kUnfocused:
      if (focused_.lock() == shown) {
        focused_.reset();
      }
      sendInput(*shown, DESKTOP_BRIDGE_FOCUS, 0, false);
      break;
    case window::Input::kShown:
    case window::Input::kHidden:
      sendInput(*shown, DESKTOP_BRIDGE_SHOWN, 0, event.kind == window::Input::kShown);
      break;
    case window::Input::kClose:
      // As the computer stops, the guest is saved with the window open, to come back with it.
      if (!event.stopping || !returning_->restoring) {
        sendInput(*shown, DESKTOP_BRIDGE_ASKED_TO_CLOSE);
      }
      break;
    case window::Input::kReset:
      shift_ = false;
      sendInput(*shown, DESKTOP_BRIDGE_RESET);
      break;
    case window::Input::kCaptureChanged:
      sendInput(*shown, DESKTOP_BRIDGE_POINTER_CAPTURED, 0, event.captured);
      break;
    case window::Input::kKeyboardCaptureChanged:
      sendInput(*shown, DESKTOP_BRIDGE_KEYBOARD_CAPTURED, 0, event.captured);
      break;
    case window::Input::kCopy:
      chord(*shown, kKeyInsert, true, false);
      break;
    case window::Input::kCut:
      chord(*shown, kKeyDelete, false, true);
      break;
    case window::Input::kPaste:
      chord(*shown, kKeyInsert, false, true);
      break;
    case window::Input::kSelectAll:
      chord(*shown, kKeyA, true, false);
      break;
    case window::Input::kSettings:
      chord(*shown, kKeyComma, true, false);
      break;
    case window::Input::kText: {
      desktop_bridge_window message = {shown->id};
      send(DESKTOP_BRIDGE_INSERT, message, event.text);
      break;
    }
    case window::Input::kChord:
      chord(*shown, linuxKey(static_cast<::Key>(event.key)), true, event.shift);
      break;
    case window::Input::kDragEnter:
      sendFormats(DESKTOP_BRIDGE_DRAGGED, event.formats);
      [[fallthrough]];
    case window::Input::kDragMotion:
      sendPointer(*shown, DESKTOP_BRIDGE_DRAG_MOTION, event, event.dragActions);
      break;
    case window::Input::kDragLeave:
      sendInput(*shown, DESKTOP_BRIDGE_DRAG_LEAVE);
      break;
    case window::Input::kDrop:
      executor_.spawn(drop(shared_from_this(), shown, event.dragAction));
      break;
    case window::Input::kDragEnded:
      sendInput(*shown, DESKTOP_BRIDGE_DRAG_ENDED, event.dragAction);
      break;
    case window::Input::kStatusSeen:
      answered(*shown, DESKTOP_BRIDGE_ANSWER_SEEN);
      break;
    case window::Input::kStatusChosen:
      answered(*shown, DESKTOP_BRIDGE_ANSWER_CHOSEN);
      break;
    case window::Input::kStatusAction:
      answered(*shown,
               event.command.empty() ? DESKTOP_BRIDGE_ANSWER_DISMISSED
                                     : DESKTOP_BRIDGE_ANSWER_PRESSED,
               event.command);
      break;
    default:
      break;
    }
  }

  void scroll(const Shown &shown, const window::Event &event) {
    // Coasting is the host's, so Linux's programs see the fingers go on until it ends, and coast
    // no further themselves.
    auto code = DESKTOP_BRIDGE_FINGERS;
    switch (event.scrollPhase) {
    case window::ScrollPhase::kWheel:
      code = DESKTOP_BRIDGE_WHEEL;
      break;
    case window::ScrollPhase::kEnded:
      return;
    case window::ScrollPhase::kMomentumEnded:
      code = DESKTOP_BRIDGE_SCROLL_ENDED;
      break;
    default:
      break;
    }
    sendInput(shown, DESKTOP_BRIDGE_SCROLL, code, false, event.scrollHorizontal,
              event.scrollVertical);
  }

  static base::Task setCursorName(ShownPointer shown, std::string name) {
    if (!co_await shown->window.setCursor(name)) {
      (void)co_await shown->window.setCursor({});
    }
  }

  // One a program puts where no window reaches is none.
  static base::Task setCaret(ShownPointer shown, window::Rectangle caret) {
    if (!co_await shown->window.setCaret(caret)) {
      (void)co_await shown->window.setCaret({});
    }
  }

  static base::Task setCursorPicture(ShownPointer shown, desktop_bridge_cursor message,
                                     std::vector<uint32_t> picture) {
    if (!co_await shown->window.setCursorImage(
            picture, message.width, message.height, message.hotspot_x, message.hotspot_y,
            message.scale ? message.scale : window::kUnitScale)) {
      (void)co_await shown->window.setCursor({});
    }
  }

  static base::Task capture(Self link, ShownPointer shown, bool pointer, bool on) {
    auto taken = pointer ? co_await shown->window.setRelativePointer(on)
                         : co_await shown->window.setKeyboardCapture(on);
    // Its going through is said as input, and its refusal here.
    if (on && !taken) {
      link->sendInput(*shown,
                      pointer ? DESKTOP_BRIDGE_POINTER_CAPTURED : DESKTOP_BRIDGE_KEYBOARD_CAPTURED);
    }
  }

  // Links and file dialogs.

  static base::Task openLink(Self link, std::string address) {
    (void)co_await link->host_->exchange.open(std::move(address));
  }

  // Takes strings, each ended by a zero byte.
  static bool readTexts(std::span<const uint8_t> payload, std::vector<std::string> &into) {
    while (!payload.empty()) {
      auto end = std::ranges::find(payload, uint8_t{0});
      if (end == payload.end()) {
        return false;
      }
      auto length = static_cast<size_t>(end - payload.begin());
      into.push_back(textOf(payload.first(length)));
      payload = payload.subspan(length + 1);
    }
    return true;
  }

  // Takes CHOOSE's strings.
  static bool readQuestion(std::span<const uint8_t> payload, Exchange::Question &into) {
    std::vector<std::string> texts;
    if (!readTexts(payload, texts) || (texts.size() < 3)) {
      return false;
    }
    into.title = caption(texts[0]);
    if (into.title.empty()) {
      into.title = (into.mode == ::DialogMode::SAVE)     ? "Save As"
                   : (into.mode == ::DialogMode::FOLDER) ? "Choose Folder"
                                                         : "Open";
    }
    into.name = texts[1];
    into.folder = texts[2];
    for (size_t at = 3; at < texts.size(); ++at) {
      auto &kind = into.kinds.emplace_back(caption(texts[at]), std::vector<std::string>());
      while ((++at < texts.size()) && !texts[at].empty()) {
        kind.second.push_back(std::move(texts[at]));
      }
    }
    return true;
  }

  static base::Task choose(Self link, ShownPointer shown, uint32_t request,
                           Exchange::Question question) {
    auto choosing = std::make_shared<Exchange::Choosing>();
    link->choosing_[request] = choosing;
    std::string path;
    base::Channel dialog;
    if (shown && shown->opened && !shown->closed) {
      dialog = co_await shown->window.makeDialog(question.title.c_str());
    } else {
      // Of a program with no window, as a script's is, and comes forward as one's first would.
      (void)co_await link->host_->forward();
      dialog = co_await window::Window::makeWindow(link->executor_, question.title.c_str());
    }
    if (dialog.valid()) {
      path =
          co_await link->host_->exchange.choose(choosing, std::move(dialog), std::move(question));
    }
    link->choosing_.erase(request);
    desktop_bridge_chosen answer = {request};
    link->send(DESKTOP_BRIDGE_CHOSEN, answer,
               path.empty() ? "" : std::string_view(path.c_str(), path.size() + 1));
  }

  // Statuses.

  // What STATUS says, as the host shows it: the newest notification's title and how many others
  // there are, and the text too of one that interrupts, which is answered where it shows.
  static window::Status statusOf(const desktop_bridge_status &message,
                                 const std::vector<std::string> &texts) {
    window::Status status;
    if ((message.state == DESKTOP_BRIDGE_STATUS_NONE) || (texts.size() < 2)) {
      return status;
    }
    if (message.state == DESKTOP_BRIDGE_STATUS_NEW) {
      auto more =
          message.others ? ", and " + std::to_string(message.others) + " more" : std::string();
      status.state = window::StatusState::kNew;
      status.line = window::statusText(texts[0], window::kMaximumStatusLine - more.size()) + more;
      return status;
    }
    status.state = window::StatusState::kCritical;
    status.kind = (message.kind == DESKTOP_BRIDGE_STATUS_CALL)    ? window::StatusKind::kCall
                  : (message.kind == DESKTOP_BRIDGE_STATUS_ALARM) ? window::StatusKind::kAlarm
                                                                  : window::StatusKind::kOther;
    status.line = window::statusText(texts[1].empty() ? texts[0] : texts[0] + ": " + texts[1]);
    for (size_t at = 2; at + 1 < texts.size(); at += 2) {
      auto title = window::statusText(texts[at + 1], window::kMaximumStatusTitle);
      if (!title.empty() && (status.actions.size() < window::kMaximumStatusActions)) {
        status.actions.push_back({texts[at], std::move(title)});
      }
    }
    return status;
  }

  // What a person did about the status of a window, or with none, of a tray icon.
  void answered(uint32_t window, uint32_t item, desktop_bridge_answer answer,
                std::string_view name = {}) {
    desktop_bridge_answered message = {window, item, static_cast<uint32_t>(answer)};
    send(DESKTOP_BRIDGE_ANSWERED, message, name);
  }

  void answered(const Shown &shown, desktop_bridge_answer answer, std::string_view name = {}) {
    answered(shown.id, 0, answer, name);
  }

  static base::Task setStatus(Self link, ShownPointer shown, window::Status status) {
    auto fresh = status.state == window::StatusState::kNew;
    auto taken = co_await shown->window.setStatus(std::move(status));
    if (!taken) {
      base::logDebug("The compositor refused the status of a window of Linux's.");
    } else if (fresh && (*taken == window::StatusState::kNone) && !shown->closed) {
      link->answered(*shown, DESKTOP_BRIDGE_ANSWER_SEEN);
    }
  }

  // Tray icons.

  // Takes TRAY's picture and strings.
  static bool readLook(const desktop_bridge_tray &message, std::span<const uint8_t> payload,
                       Tray::Look &into) {
    static_assert(DESKTOP_BRIDGE_MOST_TRAY_SIDE == bar::kMaximumPicture);
    auto picture = size_t{message.side} * message.side * sizeof(uint32_t);
    std::vector<std::string> texts;
    if ((message.side > DESKTOP_BRIDGE_MOST_TRAY_SIDE) || (picture > payload.size()) ||
        !readTexts(payload.subspan(picture), texts) || (texts.size() < 2)) {
      return false;
    }
    into.shown = message.flags & DESKTOP_BRIDGE_TRAY_SHOWN;
    into.opens = message.flags & DESKTOP_BRIDGE_TRAY_HAS_MENU;
    into.side = message.side;
    into.pixels.assign(payload.begin(), payload.begin() + static_cast<ptrdiff_t>(picture));
    into.title = caption(texts[0]);
    into.tooltip = window::statusText(texts[1]);
    into.names.assign(texts.begin() + 2, texts.end());
    return true;
  }

  // Takes TRAY_MENU's rows, each with its label after it.
  static bool readRows(std::span<const uint8_t> payload, std::vector<Tray::Row> &into) {
    while (!payload.empty()) {
      desktop_bridge_tray_row row;
      if (!take(payload, row) || (row.length > payload.size()) ||
          (into.size() >= Tray::kMostRows)) {
        return false;
      }
      auto label = window::statusText(textOf(payload.first(row.length)), Tray::kMostLabel);
      payload = payload.subspan(row.length);
      auto enabled = !(row.flags & DESKTOP_BRIDGE_ROW_DISABLED);
      auto mark = !(row.flags & DESKTOP_BRIDGE_ROW_ON)     ? bar::Mark::None
                  : (row.flags & DESKTOP_BRIDGE_ROW_RADIO) ? bar::Mark::Radio
                                                           : bar::Mark::Check;
      into.push_back({row.menu, row.row,
                      (row.flags & DESKTOP_BRIDGE_ROW_SEPARATOR) ? bar::Entry::separator({})
                      : (row.flags & DESKTOP_BRIDGE_ROW_MENU)
                          ? bar::Entry::opening({}, std::move(label), {}, enabled)
                          : bar::Entry::action({}, std::move(label), enabled, mark)});
    }
    return true;
  }

  void used(uint32_t item, Tray::Use use, int32_t row) {
    auto what = (use == Tray::Use::kPressed)  ? DESKTOP_BRIDGE_TRAY_PRESSED
                : (use == Tray::Use::kOpened) ? DESKTOP_BRIDGE_TRAY_OPENED
                                              : DESKTOP_BRIDGE_TRAY_CHOSEN;
    desktop_bridge_tray_used message = {item, static_cast<uint32_t>(what), row};
    send(DESKTOP_BRIDGE_TRAY_USED, message);
  }

  // The clipboard and drags.

  // The forms gathered since the last copy or drag, of those the host's clipboard takes.
  std::vector<window::ClipboardItem> takeItems() {
    auto items = std::exchange(items_, {});
    if (std::exchange(itemBytes_, 0) > window::kMaximumClipboardBytes) {
      base::logWarning("What a program in Linux copied is larger than the clipboard holds.");
      return {};
    }
    std::vector<window::ClipboardItem> kept;
    for (auto &item : items) {
      if (window::validClipboardFormat(item.format) &&
          (kept.size() < window::kMaximumClipboardFormats) &&
          ((item.format != window::kClipboardText) || text::valid(item.data)) &&
          std::ranges::none_of(kept,
                               [&](const auto &held) { return held.format == item.format; })) {
        kept.push_back(std::move(item));
      }
    }
    // Files the host has too are offered as its own programs offer files, at their paths there.
    for (size_t at = 0; at < kept.size(); ++at) {
      if (kept[at].format != kFileList) {
        continue;
      }
      const auto &places = host_->exchange.places;
      if (auto files = places.filesIn(kept[at].data);
          files && (kept.size() < window::kMaximumClipboardFormats)) {
        std::string data = "copy";
        for (const auto &path : files->paths) {
          data.append(1, '\0').append(path);
        }
        kept[at].data = places.listToHost(kept[at].data);
        kept.insert(kept.begin() + static_cast<ptrdiff_t>(at),
                    {std::string(window::kClipboardFiles), std::move(data)});
        break;
      }
    }
    return kept;
  }

  // Drops the files from what is copied or dragged, where the host does not let them be offered,
  // and says whether there were any.
  static bool withoutFiles(std::vector<window::ClipboardItem> &items) {
    return std::erase_if(
               items, [](const auto &item) { return item.format == window::kClipboardFiles; }) > 0;
  }

  static base::Task copy(Self link, ShownPointer shown, std::vector<window::ClipboardItem> items,
                         bool secret) {
    window::ClipboardOptions options;
    options.keep = secret ? window::ClipboardKeep::kSecret : window::ClipboardKeep::kHistory;
    ++link->copying_;
    auto copied = co_await shown->window.writeClipboard(items, options);
    if (!copied && withoutFiles(items)) {
      copied = co_await shown->window.writeClipboard(std::move(items), options);
    }
    if (copied) {
      std::vector<window::ClipboardFormat> formats;
      (void)co_await shown->window.clipboardFormats(formats, &link->known_);
      link->filesOnly_ = false;
    }
    if ((--link->copying_ == 0) && std::exchange(link->changedWhileCopying_, false)) {
      (void)co_await offerClipboard(link, shown);
    }
  }

  // Tells Linux what the clipboard holds, unless it knows, or one of its programs put it there, and
  // returns whether it did.
  static base::Async<bool> offerClipboard(Self link, ShownPointer shown) {
    if (link->copying_) {
      link->changedWhileCopying_ = true;
      co_return false;
    }
    std::vector<window::ClipboardFormat> formats;
    uint64_t generation = 0;
    if (!co_await shown->window.clipboardFormats(formats, &generation) ||
        (generation == std::exchange(link->known_, generation))) {
      co_return false;
    }
    std::vector<std::string> names;
    auto has = [&](std::string_view name) { return std::ranges::contains(names, name); };
    for (auto &format : formats) {
      names.push_back(std::move(format.format));
    }
    link->filesOnly_ = has(window::kClipboardFiles) && !has(kFileList);
    if (link->filesOnly_) {
      names.emplace_back(kFileList);
    }
    link->sendFormats(DESKTOP_BRIDGE_CLIPBOARD, names);
    co_return true;
  }

  void sendFormats(desktop_bridge_source source, const std::vector<std::string> &formats) {
    std::string names;
    for (const auto &format : formats) {
      names.append(format).push_back('\0');
    }
    desktop_bridge_formats message = {static_cast<uint32_t>(source)};
    send(DESKTOP_BRIDGE_FORMATS, message, names);
  }

  static base::Task drag(Self link, ShownPointer shown, ShownPointer icon,
                         desktop_bridge_drag message, std::vector<window::ClipboardItem> items) {
    auto started = false;
    if (shown && shown->opened && !items.empty()) {
      window::DragIcon size;
      if (icon) {
        size = {std::min(message.width, window::kMaximumDragIcon),
                std::min(message.height, window::kMaximumDragIcon), message.hotspot_x,
                message.hotspot_y};
        icon->window.setTranslucent(true);
      }
      auto actions = static_cast<uint8_t>(message.actions & window::kDragActions);
      auto *under = icon ? &icon->window : nullptr;
      // The files go with the drag, to the program it is dropped on.
      std::vector<window::DragFile> files;
      for (const auto &item : items) {
        if (auto list = (item.format == window::kClipboardFiles)
                            ? window::parseClipboardFiles(item.data)
                            : std::nullopt;
            list && (list->paths.size() <= window::kMaximumDragFiles)) {
          for (auto &path : list->paths) {
            files.push_back({std::move(path), (actions & window::kDragMove) != 0});
          }
        }
      }
      started = co_await shown->window.drag(items, std::move(files), actions, size, under);
      if (!started && withoutFiles(items)) {
        started = co_await shown->window.drag(std::move(items), actions, size, under);
      }
    }
    if (icon && !icon->closed) {
      if (started && icon->window.valid()) {
        icon->opened = true;
        link->tell(*icon);
      } else {
        link->lose(*icon);
      }
    }
    // As one that ended at once, which the button coming up before it started comes to.
    if (shown && !shown->closed && !started) {
      link->sendInput(*shown, DESKTOP_BRIDGE_DRAG_ENDED);
    }
  }

  static base::Task acceptDrag(ShownPointer shown, uint8_t action) {
    (void)co_await shown->window.acceptDrag(action);
  }

  static base::Task cancelDrag(ShownPointer shown) { (void)co_await shown->window.cancelDrag(); }

  static base::Task drop(Self link, ShownPointer shown, uint8_t action) {
    link->dropped_.clear();
    (void)co_await shown->window.dropped(link->dropped_);
    for (auto &item : link->dropped_) {
      if (item.format == kFileList) {
        item.data = link->host_->exchange.places.listToLinux(item.data);
      } else if (item.format == window::kClipboardFiles) {
        if (auto files = window::parseClipboardFiles(item.data)) {
          link->host_->exchange.give(files->paths);
        }
      }
    }
    link->sendInput(*shown, DESKTOP_BRIDGE_DROP, action);
  }

  // Answers what a program in Linux pastes, or takes of what was dropped on it.
  static base::Task give(Self link, ShownPointer shown, desktop_bridge_read message,
                         std::string format) {
    std::string data;
    if (message.source == DESKTOP_BRIDGE_DRAGGED) {
      for (const auto &item : link->dropped_) {
        if (item.format == format) {
          data = item.data;
        }
      }
    } else if (shown) {
      const auto &places = link->host_->exchange.places;
      if (format != kFileList) {
        (void)co_await shown->window.readClipboard(format, data);
      } else if (link->filesOnly_) {
        (void)co_await shown->window.readClipboard(window::kClipboardFiles, data);
        data = places.listOf(window::parseClipboardFiles(data));
      } else {
        (void)co_await shown->window.readClipboard(format, data);
        data = places.listToLinux(data);
      }
      if ((--shown->reading == 0) && shown->leaving) {
        link->forget(*shown);
      }
    }
    constexpr size_t kMost = DESKTOP_BRIDGE_MOST_PAYLOAD - sizeof(desktop_bridge_data);
    std::string_view rest = data;
    do {
      auto part = rest.substr(0, kMost);
      rest.remove_prefix(part.size());
      desktop_bridge_data answer = {message.request, rest.empty()};
      link->send(DESKTOP_BRIDGE_DATA, answer, part);
    } while (!rest.empty());
  }

  // Keeps the screen on while a program in Linux asks for that.
  static base::Task hold(Self link) {
    if (!link->holding_) {
      link->hold_ = base::Event();
      co_return;
    }
    auto held = co_await holdDisplay(link->executor_, "showing something in Linux");
    if (link->holding_) {
      link->hold_ = std::move(held);
    }
  }

  // A channel message, the most one read takes.
  static constexpr size_t kMaximumRead = 65536;

  base::Executor &executor_;
  std::shared_ptr<Host> host_;
  std::shared_ptr<Returning> returning_;
  base::Channel channel_;
  bool ended_ = false;
  bool greeted_ = false;
  bool welcomed_ = false;
  // The bridge's run (desktop_bridge_hello), and whether it has asked for the windows it had.
  uint64_t instance_ = 0;
  bool asked_ = false;
  Appearance appearance_;
  std::vector<uint64_t> layouts_;

  std::deque<std::string> outgoing_;
  size_t outgoingBytes_ = 0;
  bool writing_ = false;
  std::vector<uint8_t> partial_;

  std::map<uint32_t, ShownPointer> windows_;
  // How many of them are windows and dialogs.
  size_t framed_ = 0;
  // The window or popup with the keyboard's focus.
  std::weak_ptr<Shown> focused_;
  bool shift_ = false;
  bool capsLock_ = false;

  // What a program copied or drags, as it comes, and how many bytes it is.
  std::vector<window::ClipboardItem> items_;
  size_t itemBytes_ = 0;
  // Copies under way, whether the clipboard changed meanwhile, and the clipboard's generation that
  // Linux was last told of or a program in it made.
  unsigned copying_ = 0;
  bool changedWhileCopying_ = false;
  uint64_t known_ = 0;
  // Whether the clipboard Linux was told of has files of the host's and no list of them as Linux
  // writes one, which is made as it is read.
  bool filesOnly_ = false;
  // The file dialogs being shown, by the bridge's numbers for what asked.
  std::map<uint32_t, std::shared_ptr<Exchange::Choosing>> choosing_;

  // What was last dropped on a window of Linux's.
  std::vector<window::ClipboardItem> dropped_;

  bool holding_ = false;
  base::Event hold_;
};

Bridge::Bridge(base::Executor &executor, Host host)
    : executor_(executor), host_(std::make_shared<Host>(std::move(host))) {}

Bridge::~Bridge() {
  if (link_) {
    link_->end();
  }
}

void Bridge::connect(base::Channel channel) {
  if (link_) {
    link_->end();
  }
  link_ = std::make_shared<Link>(executor_, host_, returning_, std::move(channel), appearance_,
                                 layouts_);
  link_->start();
}

bool Bridge::asked() const { return link_ && link_->asked(); }

bool Bridge::has(std::string_view id) const { return link_ && link_->has(id); }

void Bridge::setLayouts(std::vector<uint64_t> layouts) { layouts_ = std::move(layouts); }

void Bridge::setAppearance(Appearance appearance) {
  if (appearance == appearance_) {
    return;
  }
  appearance_ = std::move(appearance);
  if (link_) {
    link_->setAppearance(appearance_);
  }
}
} // namespace desktop::vms::worker
