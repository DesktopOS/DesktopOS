#pragma once
#include "../../library/window/restore.h"
#include "../../library/window/status.h"
#include "buffers.h"
#include "clip.h"
#include "description.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "scene.h"
#include "seat.h"
#include "statuses.h"
#include "workspaces.h"
#include <algorithm>
#include <base/async.h>
#include <base/clock.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/trace.h>
#include <base/vmar.h>
#include <base/worker.h>
#include <chrono>
#include <cmath>
#include <deque>
#include <drawing/cube.h>
#include <drawing/raster.h>
#include <drawing/tone.h>
#include <filesystem/view.h>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <text/utf8.h>
#include <utility>
#include <vector>
#include <window.capnp.h>
#include <window.rpc.h>
#include <window/clipboard.h>
#include <window/cursor.h>
#include <window/drag.h>
#include <window/fence.h>
#include <window/window.h>

namespace desktop::compositor {

// The clipboard the windows of a session share, which the screen holds: what it holds, its
// generation, which changes whenever that does, and writing it for a window. See
// services/windows.md, Clipboard.
class ClipboardHost {
public:
  virtual std::shared_ptr<const Clip> clipboard() const = 0;
  virtual uint64_t clipboardGeneration() const = 0;

  // Gives true once the clipboard holds `clip`, which a large one takes a while to.
  virtual desktop::base::Async<bool> writeClipboard(uint32_t window,
                                                    std::shared_ptr<const Clip> clip,
                                                    window::ClipboardKeep keep,
                                                    uint64_t expires) = 0;

  // Where the bytes of large clips are copied and checked, drags' included, while the compositor
  // goes on.
  virtual desktop::base::Worker &clips() = 0;

  // Held by a write from its arrival until the clipboard holds it, and by a read as it finds what
  // the clipboard holds, so a program that pastes what it has just copied gets it.
  virtual desktop::base::AsyncMutex &clipboardTurn() = 0;

protected:
  ~ClipboardHost() = default;
};

// Window protocol and buffer ownership, independent of the display transport.
// wake schedules composition; carry/presented bracket one presentation pass.
class WindowService : public desktop::rpc::Window::Service {
  static constexpr uint32_t kMaximumExtent = 8192;
  static constexpr size_t kMaximumBuffers = 8;
  static constexpr size_t kMaximumEmbeddedBuffers = 4;
  // A DRM format modifier's memory planes after a GPU buffer's pixels: at most three, since DRM
  // gives a layout four.
  static constexpr size_t kMaximumPlanes = 3;
  static constexpr size_t kQueuedInput = 256;

  struct Storage {
    uint32_t identifier = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    WindowMemory memory;
    // The channel that acquired or attached it, and whether that channel has closed, which
    // releases the buffer once nothing shows it.
    const desktop::base::rpc::Server *owner = nullptr;
    bool orphaned = false;
    // Whether it is GPU memory the client attached, rather than memory acquired.
    bool attached = false;
  };

  static ::InputKind kindOf(desktop::compositor::Input kind) {
    switch (kind) {
    case desktop::compositor::Input::kKey:
      return ::InputKind::KEY;
    case desktop::compositor::Input::kMotion:
      return ::InputKind::MOTION;
    case desktop::compositor::Input::kButton:
      return ::InputKind::BUTTON;
    case desktop::compositor::Input::kScroll:
      return ::InputKind::SCROLL;
    case desktop::compositor::Input::kEnter:
      return ::InputKind::ENTER;
    case desktop::compositor::Input::kLeave:
      return ::InputKind::LEAVE;
    case desktop::compositor::Input::kFocused:
      return ::InputKind::FOCUSED;
    case desktop::compositor::Input::kUnfocused:
      return ::InputKind::UNFOCUSED;
    case desktop::compositor::Input::kReset:
      return ::InputKind::RESET;
    case desktop::compositor::Input::kClose:
      return ::InputKind::CLOSE;
    case desktop::compositor::Input::kRelativeMotion:
      return ::InputKind::RELATIVE_MOTION;
    case desktop::compositor::Input::kCaptureChanged:
      return ::InputKind::CAPTURE_CHANGED;
    case desktop::compositor::Input::kKeyboardCaptureChanged:
      return ::InputKind::KEYBOARD_CAPTURE_CHANGED;
    case desktop::compositor::Input::kCopy:
      return ::InputKind::COPY;
    case desktop::compositor::Input::kCut:
      return ::InputKind::CUT;
    case desktop::compositor::Input::kPaste:
      return ::InputKind::PASTE;
    case desktop::compositor::Input::kPlumb:
      return ::InputKind::PLUMB;
    case desktop::compositor::Input::kLauncher:
      return ::InputKind::LAUNCHER;
    case desktop::compositor::Input::kMenu:
      return ::InputKind::MENU;
    case desktop::compositor::Input::kSettings:
      return ::InputKind::SETTINGS;
    case desktop::compositor::Input::kShown:
      return ::InputKind::SHOWN;
    case desktop::compositor::Input::kHidden:
      return ::InputKind::HIDDEN;
    case desktop::compositor::Input::kSelectAll:
      return ::InputKind::SELECT_ALL;
    case desktop::compositor::Input::kDragEnter:
      return ::InputKind::DRAG_ENTER;
    case desktop::compositor::Input::kDragMotion:
      return ::InputKind::DRAG_MOTION;
    case desktop::compositor::Input::kDragLeave:
      return ::InputKind::DRAG_LEAVE;
    case desktop::compositor::Input::kDrop:
      return ::InputKind::DROP;
    case desktop::compositor::Input::kDragEnded:
      return ::InputKind::DRAG_ENDED;
    case desktop::compositor::Input::kCommand:
      return ::InputKind::COMMAND;
    case desktop::compositor::Input::kGuide:
      return ::InputKind::GUIDE;
    case desktop::compositor::Input::kGuideEnd:
      return ::InputKind::GUIDE_END;
    case desktop::compositor::Input::kHints:
      return ::InputKind::HINTS;
    case desktop::compositor::Input::kClipboardChanged:
      return ::InputKind::CLIPBOARD_CHANGED;
    case desktop::compositor::Input::kClipboard:
      return ::InputKind::CLIPBOARD;
    case desktop::compositor::Input::kScreenshotScreen:
      return ::InputKind::SCREENSHOT_SCREEN;
    case desktop::compositor::Input::kScreenshotWindow:
      return ::InputKind::SCREENSHOT_WINDOW;
    case desktop::compositor::Input::kScreenshotSelection:
      return ::InputKind::SCREENSHOT_SELECTION;
    case desktop::compositor::Input::kChord:
      return ::InputKind::CHORD;
    case desktop::compositor::Input::kStatusSeen:
      return ::InputKind::STATUS_SEEN;
    case desktop::compositor::Input::kStatusChosen:
      return ::InputKind::STATUS_CHOSEN;
    case desktop::compositor::Input::kStatusAction:
      return ::InputKind::STATUS_ACTION;
    case desktop::compositor::Input::kStatus:
      return ::InputKind::STATUS;
    case desktop::compositor::Input::kText:
      return ::InputKind::TEXT;
    case desktop::compositor::Input::kEmoji:
      return ::InputKind::EMOJI;
    }

    return ::InputKind::MOTION;
  }

  // How many bytes of text and formats one input answer carries beyond the events' own fields,
  // past which the rest wait for the next read, so a run of drags entering with many formats
  // still fits a message.
  static constexpr size_t kInputVariableBytes = 32 * 1024;

public:
  // Positions an overlay, or returns false for a window that does not choose its own position.
  // Takes the client's requested logical rectangle and returns the granted one.
  //
  // A callback rather than a pointer to the Screen, whose type this header does not see.
  using Reposition = std::function<bool(int32_t &, int32_t &, uint32_t &, uint32_t &)>;

  // Sets this window's content cursor by name; false for an unknown name. A callback like
  // Reposition, since the cursors and pointer belong to the Screen.
  using Recursor = std::function<bool(std::string_view)>;

  // Opens a dialog of this window, modeless or not, and returns the client's end of its channel,
  // or an invalid handle with the error to report.
  using Dialog =
      std::function<desktop::ChannelHandle(std::string, bool, desktop::SystemCallError &)>;

  // Opens an owner-anchored popup, returning its granted owner-relative rectangle.
  using Popup = std::function<desktop::ChannelHandle(int32_t &, int32_t &, uint32_t, uint32_t,
                                                     uint32_t &, uint32_t &, bool, ::PopupPlacement,
                                                     desktop::SystemCallError &)>;
  // Moves or resizes this window, a popup, as Window.placePopup asks, changing the request to the
  // granted rectangle in its owner's content coordinates, or returns false with the error to
  // report.
  using PlacePopup = std::function<bool(int32_t &, int32_t &, uint32_t, uint32_t, uint32_t &,
                                        uint32_t &, ::PopupPlacement, desktop::SystemCallError &)>;
  // Hides or shows this window, a popup, as Window.setPopupShown asks, setting its rectangle in its
  // owner's content coordinates, or returns false with the error to report.
  using ShowPopup = std::function<bool(bool, int32_t &, int32_t &, uint32_t &, uint32_t &,
                                       desktop::SystemCallError &)>;
  // Asks for a floating content size in logical units, changed to what is granted; false for a
  // window with no frame.
  using Resize = std::function<bool(uint32_t &, uint32_t &)>;
  using Capture = std::function<bool(bool)>;

  // Sets this window's content cursor to a client's picture; null hides it. False if the window
  // has gone.
  using Repicture = std::function<bool(std::shared_ptr<const Scene::Picture>)>;

  // Serves this window on another channel and returns the client's end, or an invalid handle with
  // the error to report. See Window.connect.
  using Connect = std::function<desktop::ChannelHandle(desktop::SystemCallError &)>;

  // Embeds a surface in this window and returns the client's end of its channel and its
  // identifier, or an invalid handle with the error to report. See Window.embed.
  using Embed = std::function<desktop::ChannelHandle(uint32_t &, desktop::SystemCallError &)>;

  // Puts an embedded surface of this window's beneath an area of its buffer, in the window's
  // scene, as a commit applies Window.placeEmbedded; an empty area takes it off. See Scene::embed.
  using Placed = std::function<void(uint32_t, Rectangle)>;

  // Opens a HUD surface of this window, the panel, at a content size in logical units, changed to
  // the granted rectangle in output coordinates. See Window.hud.
  using Hud =
      std::function<desktop::ChannelHandle(uint32_t &, uint32_t &, ::HudPlacement, bool, uint32_t,
                                           int32_t &, int32_t &, desktop::SystemCallError &)>;

  // Opens this window's menu at a content size in logical units, changed to the granted rectangle
  // in this window's content coordinates. See Window.menu.
  using Menu = std::function<desktop::ChannelHandle(uint32_t &, uint32_t &, int32_t &, int32_t &,
                                                    desktop::SystemCallError &)>;

  // Says where the panel shows each workspace, in its content's logical units. See
  // Window.setWorkspaceTargets.
  using Targets = std::function<void(std::vector<WorkspaceTarget>)>;

  // Asks for this window to enter fullscreen or leave it, setting whether it is fullscreen
  // afterwards, or returns false with the error to report. See Window.setFullscreen.
  using Fullscreen = std::function<bool(bool, bool &, desktop::SystemCallError &)>;

  // Brings this window forward, or returns the error to report. See Window.activate.
  using Activate = std::function<desktop::SystemCallError()>;

  // Moves this window where a drag of its program that carried a window was released, or returns
  // the error to report. See Window.place.
  using Place = std::function<desktop::SystemCallError(uint32_t)>;

  // Starts a drag of this window's (Window.drag) with items and files already checked, its
  // actions, its icon's size and hotspot in logical units, and whether it carries a window,
  // setting the icon's channel, which is invalid without one; or returns false with the error to
  // report.
  using Drag = std::function<bool(std::shared_ptr<const Clip>, std::vector<window::DragFile>,
                                  uint8_t, uint32_t, uint32_t, uint32_t, uint32_t, bool,
                                  desktop::ChannelHandle &, desktop::SystemCallError &)>;

  // This window's answer to the drag over it (Window.acceptDrag), or false with the error.
  using AcceptDrag = std::function<bool(uint8_t, desktop::SystemCallError &)>;

  // What the drag last dropped on this window holds, or null for none (Window.dropped), once the
  // files it carried have been given to this window's program.
  using Dropped = std::function<desktop::base::Async<std::shared_ptr<const Clip>>()>;

  // What takeItems made of a write's or a drag's items: a clip, or null with the error; and the
  // files its window::kClipboardFiles names, if it holds that, each place once.
  struct Taken {
    std::shared_ptr<const Clip> clip;
    desktop::SystemCallError error = desktop::SystemCallError::kInvalid;
    std::optional<window::ClipboardFiles> files;
  };

  // Takes the items offered to the clipboard or a drag, their bytes in the message or in `pages`,
  // into a clip charged to `payer`, checked against window/clipboard.h's bounds with `extra`
  // bytes counting toward them, or gives no clip and the error: kInvalid past the bounds, for a
  // format named twice or not a MIME type, for bytes in the message past the inline bound or
  // beside a pageset, a pageset that is not anonymous, is revocable, lacks kRead or kAlloc, or is
  // too small, or files that name none or a path that is not absolute or holds `.` or `..`;
  // kIllegalSequence for plain text that is not UTF-8; kNoMemory when the copy cannot be made. The
  // bytes are copied before they are checked, so what the writer changes in its pageset after the
  // call changes nothing. A pageset's are copied and checked on `clips`. `items` must last until
  // this is done.
  static desktop::base::Async<Taken>
  takeItems(desktop::base::Worker &clips, capnp::List<::ClipboardItem>::Reader items,
            desktop::base::Pageset pages, uint64_t extra,
            std::shared_ptr<const desktop::base::Process> payer) {
    if (items.size() > window::kMaximumClipboardFormats) {
      co_return Taken{};
    }
    std::vector<Clip::Format> formats;
    std::vector<uint64_t> offsets;
    uint64_t total = extra;
    uint64_t end = 0;
    for (auto item : items) {
      std::string_view format(item.getFormat().cStr(), item.getFormat().size());
      if (!window::validClipboardFormat(format) ||
          std::ranges::any_of(formats, [&](const auto &other) { return other.name == format; })) {
        co_return Taken{};
      }
      uint64_t size = 0;
      if (pages.valid()) {
        auto offset = item.getOffset();
        size = item.getSize();
        if ((item.getData().size() != 0) || (offset > window::kMaximumClipboardBytes) ||
            (size > window::kMaximumClipboardBytes)) {
          co_return Taken{};
        }
        end = std::max(end, offset + size);
        offsets.push_back(offset);
      } else {
        size = item.getData().size();
      }
      total += size;
      if (total > window::kMaximumClipboardBytes) {
        co_return Taken{};
      }
      formats.push_back({std::string(format), 0, size});
    }

    if (!pages.valid()) {
      if (total - extra > window::kInlineClipboardBytes) {
        co_return Taken{};
      }
      co_return checked(Clip::make(
          std::move(formats),
          [&](uint8_t *into) {
            for (auto item : items) {
              auto data = item.getData();
              std::memcpy(into, data.begin(), data.size());
              into += data.size();
            }
            return true;
          },
          payer.get()));
    }

    // Mapped only once it cannot fault under the copy: anonymous rather than served by a pager
    // the writer controls, never revoked, and every page of the range claimed, which kAlloc lets
    // this do. A holder can discard pages, which then read as zeroes, but not unclaim them.
    auto info = pages.info();
    auto rights = info.rights.as<desktop::PagesetRights>();
    constexpr auto kNeeded = desktop::PagesetRights::kRead | desktop::PagesetRights::kAlloc;
    if ((info.pageset.source != desktop::PagesetSource::kAnonymous) ||
        (info.pageset.flags & desktop::kPagesetRevocable) || ((rights & kNeeded) != kNeeded) ||
        (info.pageset.size < end)) {
      co_return Taken{};
    }
    co_return co_await clips.run(
        [pages = std::move(pages), formats = std::move(formats), offsets, end, payer] {
          Clip::Mapped from;
          if (end) {
            try {
              pages.alloc(0, end);
            } catch (const std::exception &) {
              return Taken{nullptr, desktop::SystemCallError::kNoMemory, {}};
            }
            from = Clip::map(pages, end, desktop::MemoryPermissions::kRead);
            if (!from.at) {
              return Taken{nullptr, desktop::SystemCallError::kNoMemory, {}};
            }
          }
          return checked(Clip::make(
              formats,
              [&](uint8_t *into) {
                for (size_t index = 0; index < formats.size(); ++index) {
                  std::memcpy(into, from.at + offsets[index], formats[index].size);
                  into += formats[index].size;
                }
                return true;
              },
              payer.get()));
        });
  }

  // Checks the bytes of a clip takeItems made, or of none when it could not be, as takeItems says.
  static Taken checked(std::shared_ptr<const Clip> clip) {
    Taken none{nullptr, desktop::SystemCallError::kNoMemory, {}};
    if (!clip) {
      return none;
    }
    if (const auto *text = clip->find(window::kClipboardText)) {
      auto valid = false;
      if (!clip->view([&](std::string_view bytes) {
            valid = desktop::text::valid(bytes.substr(text->offset, text->size));
          })) {
        return none;
      }
      if (!valid) {
        none.error = desktop::SystemCallError::kIllegalSequence;
        return none;
      }
    }
    std::optional<window::ClipboardFiles> files;
    if (const auto *item = clip->find(window::kClipboardFiles)) {
      std::string data;
      if (!clip->read(*item, data)) {
        return none;
      }
      files = window::parseClipboardFiles(data);
      if (!files || !std::ranges::all_of(files->paths, [](const std::string &path) {
            return desktop::filesystem::view::checkPath(path);
          })) {
        none.error = desktop::SystemCallError::kInvalid;
        return none;
      }
      // Each place once, in the order given. The set's views are of the paths kept in `listed`,
      // which does not move them.
      auto listed = std::exchange(files->paths, {});
      std::set<std::string_view, desktop::filesystem::view::PlaceLess> places;
      for (const auto &path : listed) {
        if (places.insert(path).second) {
          files->paths.push_back(path);
        }
      }
    }
    return {std::move(clip), desktop::SystemCallError::kSuccess, std::move(files)};
  }

  // Whether the program drawing this window may offer `files`, if any: what the file check answers,
  // asking about each and to change them where `moving`, or without it where they are marked cut. A
  // drag gives `moving` from its actions, since they rather than the mark say whether it moves.
  desktop::base::Async<desktop::SystemCallError>
  offered(const std::optional<window::ClipboardFiles> &files, std::optional<bool> moving) {
    if (!files || !fileCheck_) {
      co_return desktop::SystemCallError::kSuccess;
    }
    co_return co_await fileCheck_(files->paths, moving.value_or(files->cut));
  }

  // Checks files a drag hands over against window/drag.h's bounds, their paths counting toward the
  // clipboard's bytes after `bytes` of items, and converts them, or returns false: past the bounds
  // or for a path that is not absolute or holds `.` or `..`.
  static bool checkFiles(capnp::List<::DraggedFile>::Reader files,
                         std::vector<window::DragFile> &checked, size_t bytes) {
    if (files.size() > window::kMaximumDragFiles) {
      return false;
    }
    for (auto file : files) {
      std::string_view path(file.getPath().cStr(), file.getPath().size());
      bytes += path.size();
      if (bytes > window::kMaximumClipboardBytes || !desktop::filesystem::view::checkPath(path)) {
        return false;
      }
      checked.push_back({std::string(path), file.getWrite()});
    }
    return true;
  }

  // The longest cursor name a client may send: longer than any name in the set, and short enough
  // that storing one per window costs nothing.
  static constexpr size_t kMaximumCursorName = 64;

  // A target for each workspace there can be.
  static_assert(desktop::window::kMaximumWorkspaceTargets == Workspaces::kMaximumCount);

  // `executor` waits for commits' ready fences. `buffers` makes this window's buffers and chooses
  // which image of each the Scene draws. Both must outlive the service. `clipboard`, when supplied,
  // holds the session's clipboard and must also outlive every service that references it.
  WindowService(desktop::base::Executor &executor, Scene &scene, Buffers &buffers,
                std::function<void()> wake, uint32_t identifier, std::string title,
                Reposition reposition = {}, Recursor recursor = {}, Dialog dialog = {},
                Resize resize = {}, Capture capture = {}, Popup popup = {},
                ClipboardHost *clipboard = nullptr, std::function<void()> redecorate = {},
                Capture keyboard = {}, Repicture repicture = {}, Connect connect = {})
      : executor_(executor), scene_(&scene), buffers_(buffers), wake_(std::move(wake)),
        reposition_(std::move(reposition)), recursor_(std::move(recursor)),
        dialog_(std::move(dialog)), resize_(std::move(resize)), capture_(std::move(capture)),
        keyboard_(std::move(keyboard)), repicture_(std::move(repicture)),
        connect_(std::move(connect)), popup_(std::move(popup)), clipboard_(clipboard),
        identifier_(identifier), title_(std::move(title)), redecorate_(std::move(redecorate)) {}

  // Abandons a commit still waiting for its ready fence. Closing the event ends the wait, which
  // then finds no window to report to.
  ~WindowService() { dropFence(); }

  WindowService(const WindowService &) = delete;
  WindowService &operator=(const WindowService &) = delete;

  uint32_t identifier() const { return identifier_; }
  const std::string &title() const { return title_; }

  // Where the window last said its caret is (Window.setCaret), or empty.
  const Rectangle &caret() const { return caret_; }

  // The commands the window last gave with Window.setCommands, in its order.
  const std::vector<desktop::window::Command> &commands() const { return commands_; }

  // Lets this window embed surfaces, which `placed` puts where commits say. Every client window
  // but a surface embedded in one is given this.
  void allowEmbedding(Embed embed, Placed placed) {
    embed_ = std::move(embed);
    placed_ = std::move(placed);
  }

  // Serves a surface embedded in a window rather than a window: it takes only the calls that give
  // it buffers and commit them, at any generation, since they are scaled to its area whatever
  // their size. See Window.embed.
  void serveEmbedded() {
    embedded_ = true;
    // A configuration of its own from the start, so a client's first configure is answered before
    // the surface is placed.
    ++generation_;
  }
  bool embedded() const { return embedded_; }

  // The embedded surface `surface` has gone, and is placed no longer.
  void forgetEmbedded(uint32_t surface) {
    std::erase(surfaces_, surface);
    std::erase_if(placements_, [surface](const auto &each) { return each.first == surface; });
    std::erase_if(staged_, [surface](const auto &each) { return each.first == surface; });
  }

  // Lets this window open HUD surfaces and say where it shows the workspaces; only the panel's
  // service is given these.
  void setHud(Hud hud) { hud_ = std::move(hud); }
  void setTargets(Targets targets) { targets_ = std::move(targets); }

  // Lets this window open its menu; every window but an overlay is given this.
  void setMenu(Menu menu) { menu_ = std::move(menu); }

  // Lets this window move, hide and show itself; only a popup Window.popup opened is given these.
  void allowPopupControl(PlacePopup place, ShowPopup show) {
    placePopup_ = std::move(place);
    showPopup_ = std::move(show);
  }

  // Lets this window offer its controls to programs given `windows:automate` (Window.automation),
  // calling `offered` the first time it does; every window but the trusted one, a tooltip and a
  // drag's icon is given this.
  void allowAutomation(std::function<void()> offered) {
    automatable_ = true;
    offeredHeard_ = std::move(offered);
  }
  bool offersAutomation() const { return offered_; }

  // Hands this window its end of a channel a program asked for to reach its controls
  // (Compositor.automate): at once to its waiting Window.automation, or at its next. kNoCall for a
  // window that has not offered them, and kBusy past window::kMaximumAutomationWaiting not yet
  // taken.
  desktop::SystemCallError automate(desktop::base::Channel end) {
    if (!automatable_ || !offered_) {
      return desktop::SystemCallError::kNoCall;
    }
    dropClosedOffer();
    if (offering_) {
      offering_->handles.automation = std::move(end);
      offering_->reply();
      offering_.reset();
      return desktop::SystemCallError::kSuccess;
    }
    if (asked_.size() >= desktop::window::kMaximumAutomationWaiting) {
      return desktop::SystemCallError::kBusy;
    }
    asked_.push_back(std::move(end));
    return desktop::SystemCallError::kSuccess;
  }

  // Lets this window ask to be fullscreen; every window that can be is given this.
  void allowFullscreen(Fullscreen request) { fullscreenRequest_ = std::move(request); }

  // Lets this window ask to be brought forward; every window a program may activate is given this.
  void allowActivate(Activate request) { activateRequest_ = std::move(request); }

  // Lets this window be moved where a drag that carried a window left a place; every tiled window
  // other than a dialog is given this.
  void allowPlace(Place request) { placeRequest_ = std::move(request); }

  // Takes what this window says it is doing, checked, and gives the state it is taken as; every
  // tiled or floating window other than a dialog is given this. See services/status.md.
  using Report = std::function<window::StatusState(window::Status)>;
  void allowStatus(Report report) { report_ = std::move(report); }

  // Takes how this window's program comes back to it, checked, or a record with no id to take that
  // back; every tiled or floating window other than a dialog is given this. See
  // services/restore.md.
  // `kept` is whether it is brought back; `sleeping` gives the ids of its program's that are
  // asleep.
  using Remember = std::function<desktop::SystemCallError(window::Restore, bool &kept)>;
  using Sleeping = std::function<std::vector<std::string>()>;
  void allowRestore(Remember remember, Sleeping sleeping) {
    remember_ = std::move(remember);
    sleeping_ = std::move(sleeping);
  }

  // Decides whether this window may use the clipboard now; without one, it always may. See
  // Window.writeClipboard.
  void setClipboardGate(std::function<bool()> gate) { clipboardGate_ = std::move(gate); }

  // Answers whether the program drawing this window may offer files cut, copied or dragged
  // (window::kClipboardFiles): whether it sees each of `paths` whole, and may change them where
  // `write`, as a cut or a drag that may move them asks. kSuccess when it may. Without one, any may
  // be offered. See services/windows.md, Files cut and copied.
  using FileCheck = std::function<desktop::base::Async<desktop::SystemCallError>(
      std::vector<std::string> paths, bool write)>;
  void setFileCheck(FileCheck check) { fileCheck_ = std::move(check); }

  // Lets this window drag and drop: start and cancel a drag, answer one over it, and read one
  // dropped on it. Without these, each call is kNoCall. See services/windows.md, Drag and drop.
  void allowDrag(Drag drag, AcceptDrag accept, Dropped dropped, std::function<void()> cancel) {
    drag_ = std::move(drag);
    acceptDrag_ = std::move(accept);
    dropped_ = std::move(dropped);
    cancelDrag_ = std::move(cancel);
  }

  // The client process that pays for this window's buffers; see Compositor.createWindow. Shared by
  // the windows one connection makes, and the dialogs and popups they open.
  void setPayer(std::shared_ptr<const desktop::base::Process> payer) { payer_ = std::move(payer); }
  const std::shared_ptr<const desktop::base::Process> &payer() const { return payer_; }

  // The configuration last sent to this window. The generation changes only when one of the other
  // fields does, so a client passing back the generation it drew for is asking about a real change.
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  uint32_t scale() const { return scale_; }
  bool fullscreen() const { return fullscreen_; }
  uint32_t generation() const { return generation_; }

  // Handles a new size, density or fullscreen state. Does nothing if none changed.
  // The most content a floating window may have, and whether a person has resized this one by its
  // frame, as Window.configure reports them.
  struct Bounds {
    uint32_t largestWidth = 0, largestHeight = 0;
    bool resized = false;
    bool operator==(const Bounds &) const = default;
  };

  void reconfigure(uint32_t width, uint32_t height, uint32_t scale, bool fullscreen = false) {
    reconfigure(width, height, scale, fullscreen, Bounds());
  }
  void reconfigure(uint32_t width, uint32_t height, uint32_t scale, bool fullscreen,
                   Bounds bounds) {
    if (width == width_ && height == height_ && scale == scale_ && fullscreen == fullscreen_ &&
        bounds == bounds_) {
      return;
    }

    width_ = width;
    height_ = height;
    scale_ = scale;
    fullscreen_ = fullscreen;
    bounds_ = bounds;
    ++generation_;

    auto waiting = std::move(configuring_);
    configuring_.clear();

    for (auto &context : waiting) {
      answer(context);
    }
  }

  // What the window's output composes in, null for sRGB; what configure prefers, null for sRGB,
  // which is its display's own space unwarmed where it composes in another, and how configure names
  // it; and how many times brighter than ordinary white the output gets for a window that asks, one
  // unless it shows HDR. See services/color.md, Composition and HDR displays.
  struct Composition {
    sk_sp<SkColorSpace> space;
    sk_sp<SkColorSpace> preferred;
    std::optional<desktop::display::color::Named> named = desktop::display::color::Named::kSrgb;
    desktop::display::color::Primaries primaries = desktop::display::color::kSrgb;
    float headroom = 1;
    // How many times ordinary white the brightest of `space` is, and how bright the output gets at
    // this moment, which windows are tone mapped to: both `headroom` on an output lit in HDR, and
    // apart on a panel whose backlight rises only while an HDR window is on the screen.
    float range = 1;
    float room = 1;
    // The fastest and slowest the output refreshes, in thousandths of a hertz, as configure reports
    // them.
    uint32_t refreshMillihertz = 0;
    uint32_t slowestRefreshMillihertz = 0;
  };

  using Description = description::Description;

  // What a window's pixels are: their color space, null for sRGB, how many times its white the
  // brightest gets, and whether they are on the extended curve, so that ordinary colors are among
  // them and have to stay as they are whatever room there is for the rest.
  struct Colors {
    sk_sp<SkColorSpace> space;
    float brightest = 1;
    bool keepsWhite = false;
  };

  // What an output composing as `composition` says prefers, by name or chromaticities, with sRGB's
  // curve.
  static void describe(const Composition &composition, ::ColorDescription::Builder into) {
    auto described = into.initDescribed();
    if (composition.named) {
      switch (*composition.named) {
      case desktop::display::color::Named::kDisplayP3:
        described.getPrimaries().setNamed(::ColorPrimaries::DISPLAY_P3);
        break;
      case desktop::display::color::Named::kAdobeRgb:
        described.getPrimaries().setNamed(::ColorPrimaries::ADOBE_RGB);
        break;
      case desktop::display::color::Named::kBt2020:
        described.getPrimaries().setNamed(::ColorPrimaries::BT2020);
        break;
      default:
        described.getPrimaries().setNamed(::ColorPrimaries::SRGB);
        break;
      }
    } else {
      auto custom = described.getPrimaries().initCustom();
      auto set = [](::Chromaticity::Builder point, desktop::display::color::Point at) {
        point.setX(static_cast<float>(at.x));
        point.setY(static_cast<float>(at.y));
      };
      set(custom.initRed(), composition.primaries.red);
      set(custom.initGreen(), composition.primaries.green);
      set(custom.initBlue(), composition.primaries.blue);
      set(custom.initWhite(), composition.primaries.white);
    }
    described.getTransfer().setSrgb();
  }

  // What a window described as `description` is, its output composing as it does now. On the
  // extended curve as far as the output's own range goes, in the primaries it prefers, that is what
  // it composes in: within a thousandth, since a client may work the headroom out of a color space
  // it was given it in.
  Colors resolve(const Description &description) const {
    auto extended = description.transfer == Description::Transfer::kExtendedSrgb;
    if (description.preferred && extended && (composition_.range > 1) &&
        (std::abs(description.headroom - composition_.range) * 1000 < composition_.range)) {
      return {composition_.space, composition_.range, extended};
    }
    auto space = description::colorSpaceOf(description, composition_.preferred);
    return {space ? std::move(*space) : nullptr, description::brightestOf(description), extended};
  }

  // The window's output composes as `composition` says. A change of what it prefers, how bright it
  // gets for a window that asks or how fast it refreshes is a new configuration, and a window
  // drawing in the preferred primaries is drawn in the new ones. One brighter than white is drawn
  // again as the room for it changes.
  void compose(Composition composition) {
    auto preferredChanged = !sameSpace(composition.preferred, composition_.preferred) ||
                            (composition.named != composition_.named) ||
                            (composition.primaries != composition_.primaries);
    auto spaceChanged = !sameSpace(composition.space, composition_.space);
    auto brightnessChanged = composition.headroom != composition_.headroom;
    auto roomChanged = (composition.room != composition_.room) && (colors_.brightest > 1);
    auto refreshChanged =
        (composition.refreshMillihertz != composition_.refreshMillihertz) ||
        (composition.slowestRefreshMillihertz != composition_.slowestRefreshMillihertz);
    if (!preferredChanged && !spaceChanged && !brightnessChanged && !roomChanged &&
        !refreshChanged) {
      composition_.range = composition.range;
      composition_.room = composition.room;
      return;
    }
    composition_ = std::move(composition);
    if (description_.preferred) {
      colors_ = resolve(description_);
    }
    if (const auto *buffer = find(showing_);
        buffer && (preferredChanged || spaceChanged || roomChanged)) {
      scene_->show(identifier_, sceneBuffer(buffer->memory));
      scene_->damageWindow(identifier_, {0, 0, buffer->width, buffer->height});
      wake_();
    }
    if (preferredChanged || brightnessChanged || refreshChanged) {
      ++generation_;
      auto waiting = std::move(configuring_);
      configuring_.clear();
      for (auto &context : waiting) {
        answer(context);
      }
    }
  }

  // Whether two color spaces are one, null being sRGB.
  static bool sameSpace(const sk_sp<SkColorSpace> &a, const sk_sp<SkColorSpace> &b) {
    if (!a || !b) {
      return (!a || a->isSRGB()) && (!b || b->isSRGB());
    }
    return SkColorSpace::Equals(a.get(), b.get());
  }

  // The buffer as the scene draws it, in the window's color space where it has said one. It is
  // shown as it is only in the space its output composes in.
  Buffer sceneBuffer(const WindowMemory &memory) const {
    auto drawn = buffers_.drawn(memory, *scene_);
    auto image = std::move(drawn.image);
    auto space = colors_.space;
    const auto &maps = toneMaps();
    auto toneMap = maps.output;
    auto stillToneMap = maps.still;
    // A film composed on the CPU, whose pixels drawn() has just made of its samples, is converted
    // in them by table, since Skia would take longer over each frame than it is shown for.
    if (space && image && memory.samples && memory.converted && !image->isTextureBacked()) {
      if (!cube_ || !cube_->converts(space, toneMap, composition_.space)) {
        cube_ = desktop::drawing::Cube::make(space, toneMap, composition_.space);
      }
      if (cube_) {
        cube_->apply(memory.converted->data(), memory.converted->size());
        space = composition_.space;
        toneMap = nullptr;
        // Converted, the pixels get no brighter than the output does.
        stillToneMap = desktop::drawing::toneMap(std::min(colors_.brightest, composition_.room), 1,
                                                 colors_.keepsWhite);
      }
    }
    if (space && image) {
      if (!memory.described || (memory.describedFrom != image->uniqueID()) ||
          (memory.describedSpace != space)) {
        // The old image goes before what kept its storage.
        memory.described = desktop::drawing::reinterpretInPlace(image, space);
        memory.describedKeep = drawn.keep;
        memory.describedFrom = image->uniqueID();
        memory.describedSpace = space;
      }
      image = memory.described;
    }
    Buffer buffer{std::move(image), showingScale_, std::move(drawn.keep), memory.translucent};
    buffer.opaqueAround = memory.translucent && opaqueAround_;
    buffer.toneMap = std::move(toneMap);
    buffer.stillToneMap = std::move(stillToneMap);
    buffer.scanout = sameSpace(colors_.space, composition_.space) ? memory.scanout : nullptr;
    return buffer;
  }

  // What brings the window's brightest down to what its output gets now, and to ordinary white for
  // a still, each null where it is no brighter; kept, since the same ones serve every frame.
  struct ToneMaps {
    float brightest = 1;
    float room = 1;
    bool keepsWhite = false;
    sk_sp<SkColorFilter> output;
    sk_sp<SkColorFilter> still;
  };
  const ToneMaps &toneMaps() const {
    if ((toneMaps_.brightest != colors_.brightest) || (toneMaps_.room != composition_.room) ||
        (toneMaps_.keepsWhite != colors_.keepsWhite)) {
      toneMaps_ = {
          colors_.brightest, composition_.room, colors_.keepsWhite,
          desktop::drawing::toneMap(colors_.brightest, composition_.room, colors_.keepsWhite),
          desktop::drawing::toneMap(colors_.brightest, 1, colors_.keepsWhite)};
    }
    return toneMaps_;
  }

  // Shows the displayed buffer again with the image `buffers` now chooses, as when the Screen moves
  // to another backend. Damages nothing: the caller redraws everything.
  void reshow() {
    if (const auto *buffer = find(showing_)) {
      scene_->show(identifier_, sceneBuffer(buffer->memory));
    }
  }

  // Draws the window in another output's scene from here on, which has placed it, its displayed
  // buffer shown there in full. Commits already carried by the last output's passes are answered
  // with that output's.
  void moveTo(Scene &scene) {
    scene_ = &scene;
    scene_->setBackdrop(identifier_, backdrop_);
    if (const auto *buffer = find(showing_)) {
      scene_->show(identifier_, sceneBuffer(buffer->memory));
      scene_->damageWindow(identifier_, {0, 0, buffer->width, buffer->height});
    }
    // Its embedded surfaces go with it, where its last commit placed them; they show their buffers
    // there as they move too.
    for (auto surface : surfaces_) {
      scene_->embed(identifier_, surface, placement(surface));
    }
  }

  // Marks the commits whose damage pass `pass` of output `output` has taken, which no earlier pass
  // carried. A commit arriving afterward belongs to a later pass; answering it with this one would
  // answer it before its frame is drawn. A commit waiting for its ready fence or its time is not in
  // the scene yet, so no pass carries it. Each output counts its passes from 1, and answers only
  // the commits its own passes carried, so a window moving to another output is answered for what
  // it committed before as the output that drew it reaches the screen.
  void carry(uint32_t output, uint64_t pass) {
    for (auto &pending : committing_) {
      if (!pending.carried && !pending.held) {
        pending.carried = pass;
        pending.output = output;
      }
    }
  }

  // Whether the scene has a buffer of this window's to draw, and whether that gets brighter than
  // ordinary white.
  bool drawn() const { return showing_ != 0; }
  bool bright() const { return drawn() && (colors_.brightest > 1); }

  // The newest input time a frame of this window's has been measured showing; see presented().
  uint64_t measured() const { return measured_; }

  // Whether the client was last told this window is on screen; it starts shown.
  bool shown() const { return shown_; }

  // Whether a commit is waiting for a pass to carry it.
  bool waiting() const {
    return std::ranges::any_of(
        committing_, [](const Pending &pending) { return !pending.carried && !pending.held; });
  }

  // A commit that has waited longer than `limit` for its answer, as takeStale reports it.
  struct Stale {
    std::chrono::milliseconds waited;
    // The pass that carried it, or zero for none yet.
    uint64_t carried;
    // Waiting for its ready fence; for its time; its channel has closed.
    bool fenced;
    bool timed;
    bool abandoned;
  };

  // The oldest commit not yet reported that has waited longer than `limit` at `now`, which is then
  // reported, so each is reported once.
  std::optional<Stale> takeStale(desktop::base::Deadline now, std::chrono::nanoseconds limit) {
    for (auto &pending : committing_) {
      if (!pending.reported && (now - pending.since > limit)) {
        pending.reported = true;
        return Stale{std::chrono::duration_cast<std::chrono::milliseconds>(now - pending.since),
                     pending.carried, pending.fenced, pending.timed, pending.abandoned};
      }
    }
    return std::nullopt;
  }

  // When the window's commit waiting for its time is to be shown, in microseconds on the monotonic
  // clock, and whether at the refresh nearest that time rather than the first at or after it. None
  // while there is no such commit, or while its time counts from a frame not yet shown.
  struct Due {
    uint64_t target;
    bool nearest;
  };
  std::optional<Due> due() const {
    for (const auto &pending : committing_) {
      if (pending.timed && pending.target) {
        return Due{pending.target, pending.nearest};
      }
    }
    return std::nullopt;
  }

  // The commit waiting for its time enters the scene, or once its ready fence is, if it is still
  // waiting for that.
  void release() {
    for (auto &pending : committing_) {
      if (pending.timed && pending.target) {
        pending.timed = false;
        if (!pending.fenced) {
          pending.held = false;
          show(pending);
        }
        return;
      }
    }
  }

  // Called when a commit's time becomes known, so the caller can release it when that time comes
  // (due, release). Without one, a commit asking for a time is shown at once.
  void setTimed(std::function<void()> timed) { timed_ = std::move(timed); }

  // Gives the latest refresh of the window's output that `refreshed` answers with, zero for none.
  // Without one, `refreshed` answers zero.
  void setRefreshed(std::function<uint64_t()> refreshed) { refreshed_ = std::move(refreshed); }

  // Asks the client to close, unless it has yet to read that it was asked. A request, not an order:
  // the window belongs to the client until its channel closes, and nothing forces an unresponsive
  // client. A client that ignores it, or asks a person first, keeps its window, and can be asked
  // again. `stopping` says the computer is stopping (InputEvent.stopping).
  void close(bool stopping = false) {
    if (auto *unread = unreadClose()) {
      unread->stopping = unread->stopping || stopping;
      return;
    }

    desktop::compositor::Event event;
    event.kind = desktop::compositor::Input::kClose;
    event.stopping = stopping;
    post(event);
  }

  // Asks for a close as another takes this one's window over, and shows nothing more it draws.
  void retire() {
    retired_ = true;
    close();
  }

  // Queues one event, and completes a read waiting for one.
  void post(const desktop::compositor::Event &event) {
    if (event.kind == desktop::compositor::Input::kCaptureChanged) {
      captured_ = event.captured;
    }
    if (event.kind == desktop::compositor::Input::kKeyboardCaptureChanged) {
      keyboardCaptured_ = event.captured;
    }
    if (event.kind == desktop::compositor::Input::kRelativeMotion && !input_.empty() &&
        input_.back().kind == event.kind) {
      auto dx = int64_t{input_.back().dx} + event.dx;
      auto dy = int64_t{input_.back().dy} + event.dy;
      if (dx >= INT32_MIN && dx <= INT32_MAX && dy >= INT32_MIN && dy <= INT32_MAX) {
        input_.back().dx = static_cast<int32_t>(dx);
        input_.back().dy = static_cast<int32_t>(dy);
        return;
      }
    }
    if (event.kind == desktop::compositor::Input::kFocused) {
      focused_ = true;
    }
    if (event.kind == desktop::compositor::Input::kUnfocused) {
      focused_ = false;
    }
    if (event.kind == desktop::compositor::Input::kShown ||
        event.kind == desktop::compositor::Input::kHidden) {
      shown_ = event.kind == desktop::compositor::Input::kShown;
    }
    if (input_.size() == kQueuedInput) {
      std::optional<desktop::compositor::Event> close;
      if (const auto *unread = unreadClose()) {
        close = *unread;
      }
      input_.clear();
      desktop::compositor::Event recovery;
      recovery.kind = desktop::compositor::Input::kReset;
      input_.push_back(recovery);
      recovery.kind =
          focused_ ? desktop::compositor::Input::kFocused : desktop::compositor::Input::kUnfocused;
      input_.push_back(recovery);
      recovery.kind = desktop::compositor::Input::kCaptureChanged;
      recovery.captured = captured_;
      input_.push_back(recovery);
      recovery.kind = desktop::compositor::Input::kKeyboardCaptureChanged;
      recovery.captured = keyboardCaptured_;
      input_.push_back(recovery);
      recovery.kind =
          shown_ ? desktop::compositor::Input::kShown : desktop::compositor::Input::kHidden;
      input_.push_back(recovery);
      if (close) {
        input_.push_back(*close);
      }
    }

    input_.push_back(event);

    if (reading_.empty()) {
      return;
    }

    auto waiting = std::move(reading_);
    reading_.clear();

    for (auto &context : waiting) {
      answer(context);
    }
  }

  // A channel from connect, or an embedded surface's, has closed: the calls it left waiting for a
  // configuration, input or an automation channel, which nothing would answer, go now, so its
  // server can become idle (base::rpc::Server::idle) and be reaped; and the buffers it acquired or
  // attached go now, or once nothing shows them. A commit of its still held for its ready fence or
  // its time goes too, never shown. One already shown is answered by the pass that carries it, as
  // anyone's is, which keeps the buffer it replaced until nothing reads it; but it no longer holds
  // back the window's other channels, so a program that ended mid-commit cannot leave the window
  // refusing every commit until a pass comes.
  void disconnected(const desktop::base::rpc::Server *channel) {
    auto from = [channel](const auto &context) { return context.replyTarget().server == channel; };
    std::erase_if(configuring_, from);
    std::erase_if(reading_, from);
    if (offering_ && from(*offering_)) {
      offering_.reset();
    }
    for (auto pending = committing_.begin(); pending != committing_.end();) {
      if (!from(pending->context)) {
        ++pending;
      } else if (pending->held) {
        if (pending->fenced) {
          dropFence();
        }
        pending = committing_.erase(pending);
      } else {
        pending->abandoned = true;
        ++pending;
      }
    }
    for (auto &buffer : storage_) {
      buffer.orphaned |= buffer.owner == channel;
    }
    sweep();
  }

  // Answers the commits carried by passes of `output` up to `pass` before their frames reach the
  // screen, now that nothing reads the buffers they replaced: every earlier pass has been drawn,
  // and none showed one of this window's buffers as it is. `deadline` is the answer's: the latest
  // the window's next commit can arrive and make the next refresh, or zero. presented() measures
  // them once their passes reach the display.
  void composed(uint32_t output, uint64_t pass, uint64_t deadline = 0) {
    answerCarried(output, pass, deadline);
  }

  // The passes up to `pass` of output `output` reached the display at `at`, or zero if this
  // window's frames were not shown. Answers the commits they carried that composed() did not, with
  // `deadline`. Each commit's time is kept for the answer to the one after it, which composed()
  // gives no sooner than this, since a pass that answers early starts once every earlier one is on
  // the screen.
  //
  // The first frame carrying an input time newer than any before it is the one that showed that
  // input, so it is measured, from the input reaching the machine to the frame reaching the
  // display, as a ui span named "input to photon". See library/trace.md#input-to-photon.
  void presented(uint32_t output, uint64_t pass, uint64_t at, uint64_t deadline = 0) {
    auto shown = [&](const Answered &frame) {
      if (frame.output == output && frame.pass <= pass && frame.serial > shownSerial_) {
        shownSerial_ = frame.serial;
        shownAt_ = at;
      }
    };
    // Those composed() answered first, so the commits answered now are told when they were shown.
    std::ranges::for_each(answered_, shown);
    answerCarried(output, pass, deadline);
    for (auto frame = answered_.begin(); frame != answered_.end();) {
      if (frame->output != output || frame->pass > pass) {
        ++frame;
        continue;
      }
      shown(*frame);
      if (at && (frame->input > measured_) && (frame->input <= at)) {
        measured_ = frame->input;
        desktop::base::traceInterval(desktop::TraceCategory::kUi, "input to photon", frame->input,
                                     at);
      }
      frame = answered_.erase(frame);
    }
    timeFromShown();
    sweep();
  }

  desktop::base::rpc::Handled input(InputContext context) override {
    if (embedded_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    if (!context.params().getCount()) {
      context.results().initEvents(0);
      context.reply();
      co_return;
    }

    if (input_.empty()) {
      // Kept pending, as the terminal keeps a read.
      reading_.push_back(std::move(context));
      co_return;
    }

    answer(context);
    co_return;
  }

  desktop::base::rpc::Handled configure(ConfigureContext context) override {
    // A client that is behind is answered immediately; one that is current waits. Uses the
    // generation rather than a subscription, as Output.watch does, since only the client knows
    // what it was last told.
    if (context.params().getSince() != generation_) {
      answer(context);
      co_return;
    }

    configuring_.push_back(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled writeClipboard(WriteClipboardContext context) override {
    if (!clipboard_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    if (!mayUseClipboard()) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    auto params = context.params();
    auto keep = window::ClipboardKeep::kHistory;
    switch (params.getKeep()) {
    case ::ClipboardKeep::HISTORY:
      break;
    case ::ClipboardKeep::AMEND:
      keep = window::ClipboardKeep::kAmend;
      break;
    case ::ClipboardKeep::CURRENT:
      keep = window::ClipboardKeep::kCurrent;
      break;
    case ::ClipboardKeep::SECRET:
      keep = window::ClipboardKeep::kSecret;
      break;
    default:
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    auto &host = *clipboard_;
    std::weak_ptr<const void> life = life_;
    std::optional turn(co_await host.clipboardTurn().lock());
    if (life.expired()) {
      co_return;
    }
    auto taken = co_await takeItems(host.clips(), params.getItems(),
                                    context.paramHandles.pages.take(), 0, payer_);
    if (life.expired()) {
      co_return;
    }
    if (!taken.clip) {
      context.fail(taken.error);
      co_return;
    }
    if (taken.files) {
      // Another program is asked, so nobody else's copy or paste waits on its answer.
      turn.reset();
      auto error = co_await offered(taken.files, std::nullopt);
      if (life.expired()) {
        co_return;
      }
      if (error != desktop::SystemCallError::kSuccess) {
        context.fail(error);
        co_return;
      }
      turn.emplace(co_await host.clipboardTurn().lock());
      if (life.expired()) {
        co_return;
      }
    }
    // The focus may have moved meanwhile.
    if (!mayUseClipboard()) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    // A write of nothing clears the clipboard.
    (void)co_await host.writeClipboard(
        identifier_, taken.clip->formats().empty() ? nullptr : std::move(taken.clip), keep,
        params.getExpires());
    context.reply();
    co_return;
  }
  desktop::base::rpc::Handled readClipboard(ReadClipboardContext context) override {
    if (!clipboard_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto &host = *clipboard_;
    std::weak_ptr<const void> life = life_;
    std::shared_ptr<const Clip> clip;
    {
      auto turn = co_await host.clipboardTurn().lock();
      if (life.expired()) {
        co_return;
      }
      if (!mayUseClipboard()) {
        context.fail(desktop::SystemCallError::kAccessDenied);
        co_return;
      }
      clip = host.clipboard();
    }
    auto format = context.params().getFormat();
    std::string_view wanted(format.cStr(), format.size());
    const auto *found = clip ? clip->find(wanted) : nullptr;
    if (found && found->size) {
      auto results = context.results();
      results.setSize(found->size);
      if (found->size <= window::kInlineClipboardBytes) {
        auto read = [clip, found] {
          std::string bytes;
          (void)clip->read(*found, bytes);
          return bytes;
        };
        auto bytes = clip->large() ? co_await host.clips().run(read) : read();
        if (bytes.size() != found->size) {
          context.fail(desktop::SystemCallError::kNoMemory);
          co_return;
        }
        results.setData(
            capnp::Data::Reader(reinterpret_cast<const capnp::byte *>(bytes.data()), bytes.size()));
      } else {
        auto pages = co_await host.clips().run([clip, found, payer = payer_] {
          return clip->copy(found->offset, found->size, payer.get());
        });
        if (!pages.valid()) {
          context.fail(desktop::SystemCallError::kNoMemory);
          co_return;
        }
        context.handles.pages = std::move(pages);
      }
    }
    context.reply();
    co_return;
  }
  desktop::base::rpc::Handled clipboardFormats(ClipboardFormatsContext context) override {
    if (!clipboard_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto &host = *clipboard_;
    std::weak_ptr<const void> life = life_;
    auto turn = co_await host.clipboardTurn().lock();
    if (life.expired()) {
      co_return;
    }
    if (!mayUseClipboard()) {
      context.fail(desktop::SystemCallError::kAccessDenied);
      co_return;
    }
    auto clip = host.clipboard();
    auto count = clip ? static_cast<unsigned>(clip->formats().size()) : 0u;
    auto results = context.results();
    auto formats = results.initFormats(count);
    auto sizes = results.initSizes(count);
    for (unsigned i = 0; i < count; ++i) {
      const auto &format = clip->formats()[i];
      formats.set(i, capnp::Text::Reader(format.name.data(), format.name.size()));
      sizes.set(i, format.size);
    }
    results.setGeneration(host.clipboardGeneration());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled drag(DragContext context) override {
    if (!drag_ || !clipboard_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto params = context.params();
    auto actions = params.getActions();
    auto width = params.getIconWidth(), height = params.getIconHeight();
    auto error = desktop::SystemCallError::kSuccess;
    if (!(actions & window::kDragActions) || (actions & ~window::kDragActions) ||
        width > window::kMaximumDragIcon || height > window::kMaximumDragIcon ||
        (!width != !height)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    // The files' paths count toward the clipboard's bytes, so the items are held to what they
    // leave.
    uint64_t paths = 0;
    for (auto file : params.getFiles()) {
      paths += file.getPath().size();
    }
    std::weak_ptr<const void> life = life_;
    auto taken = co_await takeItems(
        clipboard_->clips(), params.getItems(), context.paramHandles.pages.take(),
        std::min<uint64_t>(paths, window::kMaximumClipboardBytes + 1), payer_);
    if (life.expired()) {
      co_return;
    }
    if (!taken.clip) {
      context.fail(taken.error);
      co_return;
    }
    std::vector<window::DragFile> files;
    if (!checkFiles(params.getFiles(), files, taken.clip->bytes())) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    // Files the program sees but may not change are dragged to be copied, not moved.
    error = co_await offered(taken.files, (actions & window::kDragMove) != 0);
    if (life.expired()) {
      co_return;
    }
    if ((error == desktop::SystemCallError::kAccessDenied) && (actions & window::kDragMove) &&
        (actions != window::kDragMove)) {
      error = co_await offered(taken.files, false);
      if (life.expired()) {
        co_return;
      }
      actions &= static_cast<uint8_t>(~window::kDragMove);
    }
    if (error != desktop::SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }
    desktop::ChannelHandle icon;
    if (!drag_(std::move(taken.clip), std::move(files), actions, width, height,
               params.getHotspotX(), params.getHotspotY(), params.getCarries(), icon, error)) {
      context.fail(error);
      co_return;
    }
    if (icon.isValid()) {
      context.handles.icon = desktop::base::Channel(icon);
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled acceptDrag(AcceptDragContext context) override {
    auto error = desktop::SystemCallError::kNoCall;
    if (!acceptDrag_ || !acceptDrag_(context.params().getAction(), error)) {
      context.fail(error);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled dropped(DroppedContext context) override {
    if (!dropped_ || !clipboard_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto &clips = clipboard_->clips();
    auto payer = payer_;
    auto items = co_await dropped_();
    if (!items) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }
    const auto &formats = items->formats();
    auto built = context.results().initItems(static_cast<unsigned>(formats.size()));
    for (unsigned index = 0; index < built.size(); ++index) {
      built[index].setFormat(
          capnp::Text::Reader(formats[index].name.data(), formats[index].name.size()));
    }
    // In the message while they fit, and otherwise in a pageset of the reader's own.
    if (items->large()) {
      auto pages = co_await clips.run(
          [items, payer] { return items->copy(0, items->bytes(), payer.get()); });
      if (!pages.valid()) {
        context.fail(desktop::SystemCallError::kNoMemory);
        co_return;
      }
      context.handles.pages = std::move(pages);
      for (unsigned index = 0; index < built.size(); ++index) {
        built[index].setOffset(formats[index].offset);
        built[index].setSize(formats[index].size);
      }
    } else {
      (void)items->view([&](std::string_view bytes) {
        for (unsigned index = 0; index < built.size(); ++index) {
          const auto &format = formats[index];
          built[index].setData(capnp::Data::Reader(
              reinterpret_cast<const capnp::byte *>(bytes.data() + format.offset), format.size));
        }
      });
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled cancelDrag(CancelDragContext context) override {
    if (!cancelDrag_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    cancelDrag_();
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled popup(PopupContext context) override {
    if (!popup_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto x = context.params().getX(), y = context.params().getY();
    auto aw = context.params().getAnchorWidth(), ah = context.params().getAnchorHeight();
    auto width = context.params().getWidth(), height = context.params().getHeight();
    // An anchor may have no width or height: a line or point to hang the popup from.
    if (!width || !height || aw > kMaximumExtent || ah > kMaximumExtent || width > kMaximumExtent ||
        height > kMaximumExtent) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    auto error = desktop::SystemCallError::kNoMemory;
    auto channel = popup_(x, y, aw, ah, width, height, context.params().getTooltip(),
                          context.params().getPlacement(), error);
    if (!channel.isValid()) {
      context.fail(error);
      co_return;
    }
    context.handles.window = desktop::base::Channel(channel);
    context.results().setX(x);
    context.results().setY(y);
    context.results().setWidth(width);
    context.results().setHeight(height);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled placePopup(PlacePopupContext context) override {
    if (!placePopup_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto x = context.params().getX(), y = context.params().getY();
    auto aw = context.params().getAnchorWidth(), ah = context.params().getAnchorHeight();
    auto width = context.params().getWidth(), height = context.params().getHeight();
    // An anchor may have no width or height: a line or point to hang the popup from.
    if (!width || !height || aw > kMaximumExtent || ah > kMaximumExtent || width > kMaximumExtent ||
        height > kMaximumExtent) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    auto error = desktop::SystemCallError::kInvalid;
    if (!placePopup_(x, y, aw, ah, width, height, context.params().getPlacement(), error)) {
      context.fail(error);
      co_return;
    }
    context.results().setX(x);
    context.results().setY(y);
    context.results().setWidth(width);
    context.results().setHeight(height);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setPopupShown(SetPopupShownContext context) override {
    if (!showPopup_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    int32_t x = 0, y = 0;
    uint32_t width = 0, height = 0;
    auto error = desktop::SystemCallError::kNotReady;
    if (!showPopup_(context.params().getShown(), x, y, width, height, error)) {
      context.fail(error);
      co_return;
    }
    context.results().setX(x);
    context.results().setY(y);
    context.results().setWidth(width);
    context.results().setHeight(height);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled hud(HudContext context) override {
    if (!hud_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto width = context.params().getWidth(), height = context.params().getHeight();
    if (!width || !height || width > kMaximumExtent || height > kMaximumExtent) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    int32_t x = 0, y = 0;
    auto error = desktop::SystemCallError::kNoMemory;
    auto channel = hud_(width, height, context.params().getPlacement(),
                        context.params().getInteractive(), context.params().getOver(), x, y, error);
    if (!channel.isValid()) {
      context.fail(error);
      co_return;
    }
    context.handles.window = desktop::base::Channel(channel);
    context.results().setX(x);
    context.results().setY(y);
    context.results().setWidth(width);
    context.results().setHeight(height);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setCommands(SetCommandsContext context) override {
    if (embedded_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto list = context.params().getCommands();
    if (list.size() > desktop::window::kMaximumCommands) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    // Read whole before any of it replaces what the window said, so a refusal changes nothing.
    std::vector<desktop::window::Command> commands;
    commands.reserve(list.size());
    auto error = desktop::SystemCallError::kSuccess;
    auto text = [&](capnp::Text::Reader given, bool empty, std::string &into) {
      std::string_view value(given.cStr(), given.size());
      if (value.size() > desktop::window::kMaximumCommandText || (!empty && value.empty())) {
        error = desktop::SystemCallError::kInvalid;
      } else if (!desktop::text::valid(value)) {
        error = desktop::SystemCallError::kIllegalSequence;
      }
      into.assign(value);
    };
    for (auto given : list) {
      auto &command = commands.emplace_back();
      auto id = given.getId();
      command.id.assign(id.cStr(), id.size());
      bool named = !command.id.empty() && command.id.size() <= desktop::window::kMaximumCommandId &&
                   std::ranges::all_of(command.id, [](char c) {
                     return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
                   });
      if (!named || std::ranges::count(commands, command.id, &desktop::window::Command::id) > 1 ||
          given.getKeywords().size() > desktop::window::kMaximumKeywords) {
        error = desktop::SystemCallError::kInvalid;
        break;
      }
      text(given.getTitle(), false, command.title);
      text(given.getKeys(), true, command.keys);
      text(given.getMenu(), true, command.menu);
      for (auto keyword : given.getKeywords()) {
        text(keyword, false, command.keywords.emplace_back());
      }
      if (error != desktop::SystemCallError::kSuccess) {
        break;
      }
      command.enabled = given.getEnabled();
      if (given.getToggle()) {
        command.checked = given.getChecked();
      }
      command.destructive = given.getDestructive();
      command.separated = given.getSeparated();
      command.radio = given.getRadio();
    }
    if (error != desktop::SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }
    commands_ = std::move(commands);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setWorkspaceTargets(SetWorkspaceTargetsContext context) override {
    if (!targets_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto list = context.params().getTargets();
    if (list.size() > desktop::window::kMaximumWorkspaceTargets) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    std::vector<WorkspaceTarget> targets;
    targets.reserve(list.size());
    for (auto target : list) {
      targets.push_back({target.getWorkspace(),
                         {static_cast<int32_t>(target.getX()), static_cast<int32_t>(target.getY()),
                          target.getWidth(), target.getHeight()}});
    }
    targets_(std::move(targets));
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled menu(MenuContext context) override {
    if (!menu_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto width = context.params().getWidth(), height = context.params().getHeight();
    if (!width || !height || width > kMaximumExtent || height > kMaximumExtent) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    int32_t x = 0, y = 0;
    auto error = desktop::SystemCallError::kNoMemory;
    auto channel = menu_(width, height, x, y, error);
    if (!channel.isValid()) {
      context.fail(error);
      co_return;
    }
    context.handles.window = desktop::base::Channel(channel);
    context.results().setX(x);
    context.results().setY(y);
    context.results().setWidth(width);
    context.results().setHeight(height);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setFullscreen(SetFullscreenContext context) override {
    if (!fullscreenRequest_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto fullscreen = false;
    auto error = desktop::SystemCallError::kNotReady;
    if (!fullscreenRequest_(context.params().getEnabled(), fullscreen, error)) {
      context.fail(error);
      co_return;
    }
    context.results().setFullscreen(fullscreen);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled activate(ActivateContext context) override {
    if (!activateRequest_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    if (auto error = activateRequest_(); error != desktop::SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled place(PlaceContext context) override {
    if (!placeRequest_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    if (auto error = placeRequest_(context.params().getPlacement());
        error != desktop::SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled refreshed(RefreshedContext context) override {
    auto results = context.results();
    results.setRefresh(refreshed_ ? refreshed_() : 0);
    results.setRefreshMillihertz(composition_.refreshMillihertz);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setGeometry(SetGeometryContext context) override {
    if (!reposition_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }

    auto x = context.params().getX();
    auto y = context.params().getY();
    auto width = context.params().getWidth();
    auto height = context.params().getHeight();

    if (width == 0 || height == 0 || width > kMaximumExtent || height > kMaximumExtent) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    if (!reposition_(x, y, width, height)) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }

    // The granted rectangle, which the caller compares with its request. The drawable size arrives
    // separately through configure, since repositioning may have changed it.
    context.results().setX(x);
    context.results().setY(y);
    context.results().setWidth(width);
    context.results().setHeight(height);
    context.reply();
    co_return;
  }

  // Staged until the next commit, as its pixels are what it describes. See show().
  desktop::base::rpc::Handled setColor(SetColorContext context) override {
    auto description = descriptionOf(context.params().getDescription());
    if (!description || !description::colorSpaceOf(*description, composition_.preferred)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    stagedColor_ = description;
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setTitle(SetTitleContext context) override {
    if (embedded_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto title = context.params().getTitle();
    if (title.size() > desktop::window::kMaximumTitleBytes) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    if (!desktop::text::valid({title.cStr(), title.size()})) {
      context.fail(desktop::SystemCallError::kIllegalSequence);
      co_return;
    }
    if (std::string_view(title.cStr(), title.size()) != title_) {
      title_.assign(title.cStr(), title.size());
      if (redecorate_) {
        redecorate_();
      }
      wake_();
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setStatus(SetStatusContext context) override {
    if (embedded_ || !report_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto status = desktop::window::read(context.params().getStatus());
    if (auto problem = desktop::window::problemOf(status);
        problem != desktop::window::StatusProblem::kNone) {
      context.fail(problem == desktop::window::StatusProblem::kNotText
                       ? desktop::SystemCallError::kIllegalSequence
                       : desktop::SystemCallError::kInvalid);
      co_return;
    }
    context.results().setShown(static_cast<::StatusState>(report_(std::move(status))));
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setRestore(SetRestoreContext context) override {
    if (embedded_ || !remember_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto restore = desktop::window::read(context.params().getRestore());
    if (!restore.id.empty() && !desktop::window::acceptable(restore)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    auto kept = false;
    if (auto status = remember_(std::move(restore), kept);
        status != desktop::SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setKept(kept);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled asleep(AsleepContext context) override {
    if (embedded_ || !sleeping_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto found = sleeping_();
    auto ids = context.results().initIds(static_cast<unsigned>(found.size()));
    for (unsigned index = 0; index < ids.size(); ++index) {
      ids.set(index, found[index]);
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setCursor(SetCursorContext context) override {
    if (embedded_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto name = context.params().getName();
    if (name.size() > kMaximumCursorName) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    if (!recursor_ || !recursor_(std::string_view(name.cStr(), name.size()))) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setCaret(SetCaretContext context) override {
    if (embedded_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    // Kept within what a window can be, so the arithmetic with it cannot overflow.
    auto parameters = context.params();
    constexpr auto kFarthest = static_cast<int32_t>(kMaximumExtent);
    if (parameters.getX() < -kFarthest || parameters.getX() > kFarthest ||
        parameters.getY() < -kFarthest || parameters.getY() > kFarthest ||
        parameters.getWidth() > kMaximumExtent || parameters.getHeight() > kMaximumExtent) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    caret_ = {parameters.getX(), parameters.getY(), parameters.getWidth(), parameters.getHeight()};
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setBackdrop(SetBackdropContext context) override {
    if (embedded_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto parameters = context.params();
    backdrop_ = parameters.getGlass() ? std::optional(parameters.getPlain()) : std::nullopt;
    scene_->setBackdrop(identifier_, backdrop_);
    wake_();
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setCursorImage(SetCursorImageContext context) override {
    auto parameters = context.params();
    auto width = parameters.getWidth();
    auto height = parameters.getHeight();
    auto hotspotX = parameters.getHotspotX();
    auto hotspotY = parameters.getHotspotY();
    auto scale = parameters.getScale();
    auto pixels = parameters.getPixels();
    if (!repicture_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    auto empty = width == 0 && height == 0;
    if (width > desktop::window::kMaximumCursorSide ||
        height > desktop::window::kMaximumCursorSide ||
        pixels.size() > desktop::window::kMaximumCursorBytes ||
        pixels.size() != size_t{width} * height * 4 || scale == 0 ||
        (!empty && (hotspotX >= width || hotspotY >= height))) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    std::shared_ptr<const Scene::Picture> picture;
    if (!empty) {
      // Copied, since the message's memory is gone once this returns.
      auto info = SkImageInfo::Make(static_cast<int>(width), static_cast<int>(height),
                                    kBGRA_8888_SkColorType, kPremul_SkAlphaType);
      auto image = SkImages::RasterFromData(
          info, SkData::MakeWithCopy(pixels.begin(), pixels.size()), size_t{width} * 4);
      if (!image) {
        context.fail(desktop::SystemCallError::kNoMemory);
        co_return;
      }
      picture = std::make_shared<Scene::Picture>(
          Scene::Picture{std::move(image), hotspotX, hotspotY, scale});
    }
    if (!repicture_(std::move(picture))) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setRelativePointer(SetRelativePointerContext context) override {
    if (!capture_) {
      context.fail(desktop::SystemCallError::kNoCall);
    } else if (!capture_(context.params().getEnabled())) {
      context.fail(desktop::SystemCallError::kNotReady);
    } else {
      context.reply();
    }
    co_return;
  }

  desktop::base::rpc::Handled setKeyboardCapture(SetKeyboardCaptureContext context) override {
    if (!keyboard_) {
      context.fail(desktop::SystemCallError::kNoCall);
    } else if (!keyboard_(context.params().getEnabled())) {
      context.fail(desktop::SystemCallError::kNotReady);
    } else {
      context.reply();
    }
    co_return;
  }

  desktop::base::rpc::Handled dialog(DialogContext context) override {
    if (!dialog_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }

    auto title = context.params().getTitle();
    if (!desktop::text::valid({title.cStr(), title.size()})) {
      context.fail(desktop::SystemCallError::kIllegalSequence);
      co_return;
    }
    auto error = desktop::SystemCallError::kNoMemory;
    auto channel =
        dialog_(std::string(title.cStr(), title.size()), context.params().getModeless(), error);
    if (!channel.isValid()) {
      context.fail(error);
      co_return;
    }

    context.handles.window = desktop::base::Channel(channel);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setSize(SetSizeContext context) override {
    auto width = context.params().getWidth();
    auto height = context.params().getHeight();
    if (width == 0 || height == 0 || width > kMaximumExtent || height > kMaximumExtent) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    if (!resize_ || !resize_(width, height)) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }

    context.results().setWidth(width);
    context.results().setHeight(height);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled embed(EmbedContext context) override {
    if (!embed_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    uint32_t surface = 0;
    auto error = desktop::SystemCallError::kNoMemory;
    auto channel = embed_(surface, error);
    if (!channel.isValid()) {
      context.fail(error);
      co_return;
    }
    surfaces_.push_back(surface);
    context.results().setSurface(surface);
    context.handles.channel = desktop::base::Channel(channel);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled placeEmbedded(PlaceEmbeddedContext context) override {
    auto parameters = context.params();
    auto surface = parameters.getSurface();
    if (!embed_ || std::ranges::find(surfaces_, surface) == surfaces_.end()) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }
    // Kept within what a buffer can be, so the arithmetic placing it cannot overflow.
    if (parameters.getX() > kMaximumExtent || parameters.getY() > kMaximumExtent ||
        parameters.getWidth() > kMaximumExtent || parameters.getHeight() > kMaximumExtent) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    Rectangle area{static_cast<int32_t>(parameters.getX()), static_cast<int32_t>(parameters.getY()),
                   parameters.getWidth(), parameters.getHeight()};
    if (area.empty()) {
      area = {};
    }
    std::erase_if(staged_, [surface](const auto &each) { return each.first == surface; });
    staged_.emplace_back(surface, area);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled acquire(AcquireContext context) override {
    auto width = context.params().getWidth();
    auto height = context.params().getHeight();

    // Ten bits a component is for buffers drawn on the GPU, which the compositor never draws on the
    // CPU; see services/color.md, Window buffers in ten bits.
    auto format = context.params().getFormat();
    auto matrix = context.params().getMatrix();
    auto samples = format == ::PixelFormat::NV12 || format == ::PixelFormat::P010;
    if (width == 0 || height == 0 || width > kMaximumExtent || height > kMaximumExtent ||
        (format != ::PixelFormat::XRGB8888 && format != ::PixelFormat::ARGB8888 && !samples) ||
        (samples && matrix != ::SampleMatrix::BT601 && matrix != ::SampleMatrix::BT709 &&
         matrix != ::SampleMatrix::BT2020)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    if (!roomFor(false)) {
      context.fail(desktop::SystemCallError::kNoMemory);
      co_return;
    }

    std::string why;
    std::optional<WindowMemory> memory;
    if (samples) {
      desktop::compositor::Samples described{static_cast<uint8_t>(matrix),
                                             context.params().getFullRange(),
                                             format == ::PixelFormat::P010};
      memory = buffers_.makeSamples(width, height, described, why);
    } else {
      memory = buffers_.make(width, height, format == ::PixelFormat::ARGB8888, why);
    }
    desktop::PagesetHandle copy;
    desktop::PagesetHandle chromaCopy;

    try {
      if (!memory) {
        throw std::runtime_error(why);
      }

      // The client's handle to the same pages. It may write them but cannot shrink them, since a
      // pageset only grows, so they keep covering the stride and height returned here.
      // The client pays for its buffers, so a program drawing many large windows is what a page
      // limit or the out-of-memory killer finds, not the compositor.
      constexpr auto kRights = desktop::PagesetRights::kTransfer | desktop::PagesetRights::kRead |
                               desktop::PagesetRights::kWrite | desktop::PagesetRights::kObserve;
      if (memory->charged && payer_) {
        memory->pages.chargeIfRunning(payer_->handle());
        if (memory->samples) {
          memory->chroma.chargeIfRunning(payer_->handle());
        }
      }
      copy = memory->pages.duplicate(kRights).release();
      if (memory->samples) {
        chromaCopy = memory->chroma.duplicate(kRights).release();
      }
    } catch (const std::exception &thrown) {
      desktop::base::logWarning("Could not give window %u a %ux%u buffer: %s.", identifier_, width,
                                height, thrown.what());
      context.fail(desktop::SystemCallError::kNoMemory);
      co_return;
    }

    Storage buffer{nextBuffer_++, width, height, std::move(*memory), context.replyTarget().server};
    context.results().setBuffer(buffer.identifier);
    context.results().setStride(buffer.memory.stride);
    context.handles.pages = desktop::base::Pageset(copy);
    if (buffer.memory.samples) {
      context.results().setChromaStride(buffer.memory.chromaStride);
      context.handles.chroma = desktop::base::Pageset(chromaCopy);
    }
    storage_.push_back(std::move(buffer));

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled attach(AttachContext context) override {
    auto parameters = context.params();
    auto format = parameters.getFormat();
    auto matrix = parameters.getMatrix();
    GpuLayout layout{parameters.getWidth(),
                     parameters.getHeight(),
                     parameters.getStride(),
                     parameters.getOffset(),
                     parameters.getModifier(),
                     format == ::PixelFormat::ARGB8888,
                     format == ::PixelFormat::XRGB2101010};
    auto planes = parameters.getPlanes();
    if (planes.size() <= kMaximumPlanes) {
      for (auto plane : planes) {
        layout.planes.push_back({plane.getOffset(), plane.getPitch()});
      }
    }
    // Video samples: a plane of luma, of a byte or two a sample, and one of chroma after it, half
    // as wide, rounded up, of a pair a sample, both in the layout's tiling.
    auto samples = format == ::PixelFormat::NV12 || format == ::PixelFormat::P010;
    uint32_t bytes = samples ? (format == ::PixelFormat::P010 ? 2 : 1) : sizeof(uint32_t);
    if (samples) {
      layout.samples = desktop::compositor::Samples{
          static_cast<uint8_t>(matrix), parameters.getFullRange(), format == ::PixelFormat::P010};
    }
    auto resource = context.paramHandles.resource.take();
    if (layout.width == 0 || layout.height == 0 || layout.width > kMaximumExtent ||
        layout.height > kMaximumExtent || layout.stride < layout.width * bytes ||
        (format != ::PixelFormat::XRGB8888 && format != ::PixelFormat::ARGB8888 &&
         format != ::PixelFormat::XRGB2101010 && !samples) ||
        (samples &&
         (planes.size() != 1 || layout.planes.front().pitch < (layout.width + 1) / 2 * 2 * bytes ||
          (matrix != ::SampleMatrix::BT601 && matrix != ::SampleMatrix::BT709 &&
           matrix != ::SampleMatrix::BT2020))) ||
        (planes.size() > kMaximumPlanes) || !resource.valid()) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    if (!roomFor(true)) {
      context.fail(desktop::SystemCallError::kNoMemory);
      co_return;
    }

    std::string why;
    auto error = desktop::SystemCallError::kInvalid;
    auto chroma = samples ? context.paramHandles.chroma.take() : desktop::base::Channel();
    auto memory = buffers_.attach(std::move(resource), std::move(chroma), layout, why, error);
    if (!memory) {
      if (error != desktop::SystemCallError::kNoCall) {
        desktop::base::logWarning("Could not give window %u a %ux%u GPU buffer: %s.", identifier_,
                                  layout.width, layout.height, why.c_str());
      }
      context.fail(error);
      co_return;
    }

    Storage buffer{nextBuffer_++,
                   layout.width,
                   layout.height,
                   std::move(*memory),
                   context.replyTarget().server,
                   false,
                   true};
    context.results().setBuffer(buffer.identifier);
    storage_.push_back(std::move(buffer));
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled automation(AutomationContext context) override {
    if (!automatable_) {
      context.fail(desktop::SystemCallError::kNoCall);
      co_return;
    }
    dropClosedOffer();
    if (offering_) {
      context.fail(desktop::SystemCallError::kBusy);
      co_return;
    }
    if (!std::exchange(offered_, true) && offeredHeard_) {
      offeredHeard_();
    }
    if (!asked_.empty()) {
      context.handles.automation = std::move(asked_.front());
      asked_.pop_front();
      context.reply();
      co_return;
    }
    offering_.emplace(std::move(context));
    co_return;
  }

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto error = desktop::SystemCallError::kNoCall;
    auto channel = connect_ ? connect_(error) : desktop::ChannelHandle();
    if (!channel.isValid()) {
      context.fail(error);
      co_return;
    }
    context.handles.window = desktop::base::Channel(channel);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled release(ReleaseContext context) override {
    auto wanted = context.params().getBuffer();

    for (auto entry = storage_.begin(); entry != storage_.end(); ++entry) {
      if (entry->identifier != wanted) {
        continue;
      }

      if (inUse(wanted)) {
        context.fail(desktop::SystemCallError::kNotReady);
        co_return;
      }

      storage_.erase(entry);
      context.reply();
      co_return;
    }

    context.fail(desktop::SystemCallError::kNotFound);
    co_return;
  }

  desktop::base::rpc::Handled commit(CommitContext context) override {
    auto wanted = context.params().getBuffer();
    const auto *buffer = retired_ ? nullptr : find(wanted);

    if (buffer == nullptr) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    if ((!embedded_ && context.params().getGeneration() != generation_) ||
        context.params().getScale() == 0) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    // One at a time, though a commit whose channel has closed holds back no other (disconnected).
    if (std::ranges::any_of(committing_,
                            [](const Pending &pending) { return !pending.abandoned; })) {
      context.fail(desktop::SystemCallError::kNotReady);
      co_return;
    }

    Pending pending{std::move(context), wanted};
    pending.since = desktop::base::MonotonicClock::now();
    pending.serial = ++serial_;

    // A fence already ready, as one whose producer finished before committing, is no fence.
    if (pending.context.paramHandles.ready.valid()) {
      desktop::base::Event ready(pending.context.paramHandles.ready.take());
      if (!(ready.signals() & window::kFrameReady)) {
        pending.held = pending.fenced = true;
        fence_ = std::make_shared<Fence>(std::move(ready), this);
        executor_.spawn(awaitReady(executor_, fence_));
      }
    }

    // A time counted from the frame before is known once that frame is shown, unless there is none
    // to wait for: this is the window's first commit, or the one before it was never shown.
    auto target = pending.context.params().getTarget();
    if (target && timed_) {
      pending.held = pending.timed = true;
      pending.nearest = pending.context.params().getNearest();
      if (!pending.context.params().getRelative()) {
        pending.target = std::min(target, microsecondsNow() + kFurthestTarget);
      } else {
        pending.after = std::min(target, kFurthestTarget);
        auto before = pending.serial - 1;
        auto waits =
            std::ranges::any_of(
                answered_, [before](const Answered &frame) { return frame.serial == before; }) ||
            std::ranges::any_of(
                committing_, [before](const Pending &earlier) { return earlier.serial == before; });
        if (!waits) {
          auto from = (shownSerial_ == before && shownAt_) ? shownAt_ : microsecondsNow();
          pending.target = std::min(from + pending.after, microsecondsNow() + kFurthestTarget);
        }
      }
    }

    committing_.push_back(std::move(pending));
    auto &added = committing_.back();
    if (!added.held) {
      show(added);
    } else if (added.timed && added.target) {
      timed_();
    }
    co_return;
  }

private:
  // A commit answered before its pass reached the display: the pass, the input time it carried,
  // which presented() measures, and the commit's number.
  struct Answered {
    uint32_t output;
    uint64_t pass;
    uint64_t input;
    uint64_t serial;
  };

  // How far ahead a commit may ask to be shown; one asking for later is shown this far ahead.
  static constexpr uint64_t kFurthestTarget = 1'000'000;

  static uint64_t microsecondsNow() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                     desktop::base::MonotonicClock::now().time_since_epoch())
                                     .count());
  }

  struct Pending {
    CommitContext context;
    uint32_t buffer = 0;
    std::vector<uint32_t> released;
    // The pass that carried it, or zero before one has, and its output.
    uint64_t carried = 0;
    uint32_t output = 0;
    // Not yet shown: waiting for its ready fence, for its time, or both.
    bool held = false;
    bool fenced = false;
    bool timed = false;
    // When a commit waiting for its time is to be shown, in microseconds on the monotonic clock,
    // and whether at the refresh nearest it; zero while that counts from when the commit before was
    // shown, which is not yet known, and `after` is how long after that.
    uint64_t target = 0;
    uint64_t after = 0;
    bool nearest = false;
    // Its channel has closed, and it no longer holds back another commit (disconnected).
    bool abandoned = false;
    // When it arrived, and whether takeStale has reported it.
    desktop::base::Deadline since;
    bool reported = false;
    // The window's commits are numbered from 1 as they arrive, so its answer can say when the one
    // before it was shown.
    uint64_t serial = 0;
  };

  // A commit waiting for a time counted from when the one before it was shown learns that time,
  // or now, if that one was not shown.
  void timeFromShown() {
    for (auto &pending : committing_) {
      if (pending.timed && !pending.target && (pending.serial == shownSerial_ + 1)) {
        auto now = microsecondsNow();
        pending.target =
            std::min((shownAt_ ? shownAt_ : now) + pending.after, now + kFurthestTarget);
        timed_();
        return;
      }
    }
  }

  // Stops waiting for the held commit's fence, as the window does when it goes.
  void dropFence() {
    if (fence_) {
      fence_->owner = nullptr;
      fence_->ready.reset();
      fence_.reset();
    }
  }

  // A commit's ready fence while it is awaited. Shared with the coroutine awaiting it, which can
  // resume after the window is gone; the window clears `owner` and closes `ready` as it goes.
  struct Fence {
    Fence(desktop::base::Event event, WindowService *window)
        : ready(std::move(event)), owner(window) {}

    desktop::base::Event ready;
    WindowService *owner;
  };

  // Not a handler: a handler suspended here would hold a context whose server the client can close.
  // The frame holds nothing of the window's but `fence`.
  static desktop::base::Task awaitReady(desktop::base::Executor &executor,
                                        std::shared_ptr<Fence> fence) {
    desktop::base::Awaitable wait(executor, fence->ready.handle(),
                                  window::kFrameReady | kSignalPeerClosed);
    auto status = co_await wait;

    // Checked before the peer closing, which a producer that set the signal and then exited also
    // reports.
    auto ready = status == desktop::SystemCallError::kSuccess &&
                 (wait.observed() & window::kFrameReady) != 0;
    if (fence->owner) {
      fence->owner->settle(ready);
    }
  }

  // Ends the wait for the held commit's fence: shows it, unless it is still waiting for its time,
  // or fails it when the producer went away without saying its buffer was drawn.
  void settle(bool ready) {
    fence_.reset();

    auto fenced =
        std::ranges::find_if(committing_, [](const Pending &pending) { return pending.fenced; });
    if (fenced == committing_.end()) {
      return;
    }

    if (!ready) {
      fenced->context.fail(desktop::SystemCallError::kPeerClosed);
      committing_.erase(fenced);
      return;
    }

    fenced->fenced = false;
    if (!fenced->timed) {
      fenced->held = false;
      show(*fenced);
    }
  }

  // Answers the commits carried by passes of `output` up to `pass`, giving back the buffers they
  // replaced, and keeps their input times for presented().
  void answerCarried(uint32_t output, uint64_t pass, uint64_t deadline) {
    for (auto pending = committing_.begin(); pending != committing_.end();) {
      if (!pending->carried || (pending->output != output) || (pending->carried > pass)) {
        ++pending;
        continue;
      }

      auto released =
          pending->context.results().initReleased(static_cast<unsigned>(pending->released.size()));
      for (unsigned index = 0; index < released.size(); ++index) {
        released.set(index, pending->released[index]);
      }
      pending->context.results().setDeadline(deadline);
      pending->context.results().setShown((shownSerial_ + 1 == pending->serial) ? shownAt_ : 0);
      answered_.push_back({pending->output, pending->carried, pending->context.params().getInput(),
                           pending->serial});

      pending->context.reply();
      pending = committing_.erase(pending);
    }
    sweep();
  }

  // Puts a commit's buffer in the scene and asks for a pass to draw it.
  void show(Pending &pending) {
    const auto *buffer = find(pending.buffer);

    // The replaced buffer becomes writable only after this commit completes.
    if (showing_ != 0 && showing_ != pending.buffer && find(showing_) != nullptr) {
      pending.released.push_back(showing_);
    }

    // A buffer of another size or scale than the one it replaces changes all of the window,
    // whatever the commit says: damage is relative to what was shown, which had other pixels.
    const auto *replaced = find(showing_);
    auto resized = !replaced || (replaced->width != buffer->width) ||
                   (replaced->height != buffer->height) ||
                   (showingScale_ != pending.context.params().getScale());
    showing_ = pending.buffer;

    // A description set since the last commit applies from this one, to all of its pixels.
    if (stagedColor_) {
      description_ = *stagedColor_;
      auto colors = resolve(description_);
      resized = resized || !sameSpace(colors.space, colors_.space) ||
                (colors.brightest != colors_.brightest);
      colors_ = std::move(colors);
      stagedColor_.reset();
    }

    showingScale_ = pending.context.params().getScale();
    // Translucent only over its surfaces, as a window with none has nothing to say of.
    opaqueAround_ = !embedded_ && pending.context.params().getOpaqueAround();
    scene_->show(identifier_, sceneBuffer(buffer->memory));

    // Placements asked for since the last commit apply with this one, which drew around them.
    for (auto &[surface, area] : std::exchange(staged_, {})) {
      std::erase_if(placements_, [surface](const auto &each) { return each.first == surface; });
      if (!area.empty()) {
        placements_.emplace_back(surface, area);
      }
      if (placed_) {
        placed_(surface, area);
      }
    }

    // A window's first frame is shown in full, as is one of a new size. After that, a commit
    // reports which pixels changed, and a commit that changed none is answered without drawing
    // anything.
    if (resized) {
      scene_->damageWindow(identifier_, {0, 0, buffer->width, buffer->height});
    } else {
      for (auto damage : pending.context.params().getDamage()) {
        // Past what a buffer can be is past the buffer, and would overflow placing it.
        if (damage.getX() > kMaximumExtent || damage.getY() > kMaximumExtent) {
          continue;
        }
        scene_->damageWindow(identifier_, {static_cast<int32_t>(damage.getX()),
                                           static_cast<int32_t>(damage.getY()),
                                           std::min(damage.getWidth(), kMaximumExtent),
                                           std::min(damage.getHeight(), kMaximumExtent)});
      }
    }

    wake_();
  }

  // Whether a buffer must stay: displayed, about to be displayed by a commit waiting for its ready
  // fence or its time, or replaced by a commit not yet answered, so possibly still read.
  bool inUse(uint32_t identifier) const {
    if (identifier == showing_) {
      return true;
    }
    for (const auto &pending : committing_) {
      if (pending.held && pending.buffer == identifier) {
        return true;
      }
      for (auto released : pending.released) {
        if (released == identifier) {
          return true;
        }
      }
    }
    return false;
  }

  // Releases the buffers whose channel has closed that nothing uses now.
  void sweep() {
    std::erase_if(storage_, [this](const Storage &buffer) {
      return buffer.orphaned && !inUse(buffer.identifier);
    });
  }

  // Where the last commit placed an embedded surface, empty for nowhere.
  Rectangle placement(uint32_t surface) const {
    for (const auto &[each, area] : placements_) {
      if (each == surface) {
        return area;
      }
    }
    return {};
  }

  // An embedded surface holds fewer, since the window it is in pays for them.
  // Whether another buffer, attached or acquired, may be added: a window holds eight of each kind,
  // and a surface embedded in one four it acquired, which the window's program pays for, and
  // window::kMaximumEmbeddedAttached attached, the GPU memory of the program drawing into it. The
  // first refusal is logged, since a window that keeps its buffers is refused for every picture.
  bool roomFor(bool attached) {
    auto held = static_cast<size_t>(std::ranges::count_if(
        storage_, [attached](const Storage &each) { return each.attached == attached; }));
    auto most = !embedded_ ? kMaximumBuffers
                : attached ? desktop::window::kMaximumEmbeddedAttached
                           : kMaximumEmbeddedBuffers;
    if (held < most) {
      return true;
    }
    if (!std::exchange(refusedRoom_, true)) {
      desktop::base::logWarning("Window %u has %zu %s buffers, and may have no more.", identifier_,
                                held, attached ? "attached" : "acquired");
    }
    return false;
  }

  const Storage *find(uint32_t identifier) const {
    for (const auto &buffer : storage_) {
      if (buffer.identifier == identifier) {
        return &buffer;
      }
    }

    return nullptr;
  }

  // The close request the client has yet to read, or null.
  desktop::compositor::Event *unreadClose() {
    auto found = std::ranges::find(input_, desktop::compositor::Input::kClose,
                                   &desktop::compositor::Event::kind);
    return found == input_.end() ? nullptr : &*found;
  }

  void answer(InputContext &context) {
    auto wanted = context.params().getCount();
    auto count = wanted < input_.size() ? wanted : static_cast<uint32_t>(input_.size());

    // Past the budget for text and formats, the rest wait, though the first always goes.
    size_t variable = 0;
    for (uint32_t index = 0; index < count; ++index) {
      const auto &event = input_[index];
      auto bytes = event.text.size() + event.command.size();
      for (const auto &format : event.formats) {
        bytes += format.size() + 8;
      }
      if (index && variable + bytes > kInputVariableBytes) {
        count = index;
        break;
      }
      variable += bytes;
    }
    auto events = context.results().initEvents(count);

    for (uint32_t index = 0; index < count; ++index) {
      const auto &event = input_.front();
      auto built = events[index];

      built.setKind(kindOf(event.kind));
      built.setX(event.x);
      built.setY(event.y);
      built.setPastX(event.pastX);
      built.setPastY(event.pastY);
      built.setScrollVertical(event.scrollVertical);
      built.setScrollHorizontal(event.scrollHorizontal);
      built.setScrollPhase(static_cast<::ScrollPhase>(event.scrollPhase));
      built.setDx(event.dx);
      built.setDy(event.dy);
      built.setCaptured(event.captured);
      built.setDismissedPopup(event.dismissedPopup);
      built.setStopping(event.stopping);
      built.setTime(event.time);
      built.setDragActions(event.dragActions);
      built.setDragAction(event.dragAction);
      built.setPlacement(event.placement);
      if (!event.formats.empty()) {
        auto formats = built.initFormats(static_cast<unsigned>(event.formats.size()));
        for (unsigned each = 0; each < formats.size(); ++each) {
          const auto &format = event.formats[each];
          formats.set(each, capnp::Text::Reader(format.data(), format.size()));
        }
      }

      // Converts the seat's numeric codes back to the device classes' enums; the kind says which
      // one `code` holds.
      if (event.kind == desktop::compositor::Input::kKey ||
          event.kind == desktop::compositor::Input::kChord) {
        built.setKey(static_cast<::Key>(event.code));
        built.setKeyAction(static_cast<::KeyAction>(event.action));
        built.setText(event.text);
        built.setShift(event.shift);
      } else if (event.kind == desktop::compositor::Input::kText) {
        built.setText(event.text);
      } else if (event.kind == desktop::compositor::Input::kCommand ||
                 event.kind == desktop::compositor::Input::kStatusAction) {
        built.setCommand(event.command);
      } else if (event.kind == desktop::compositor::Input::kButton) {
        built.setButton(static_cast<::Button>(event.code));
        built.setButtonAction(static_cast<::ButtonAction>(event.action));
      }

      input_.pop_front();
    }

    context.reply();
  }

  // Forgets a Window.automation waiting on a channel that has closed, which can answer no one.
  void dropClosedOffer() {
    if (!offering_) {
      return;
    }
    const auto *server = offering_->replyTarget().server;
    if (!server || server->finished()) {
      offering_.reset();
    }
  }

  void answer(ConfigureContext &context) {
    context.results().setWidth(width_);
    context.results().setHeight(height_);
    context.results().setScale(scale_);
    context.results().setGeneration(generation_);
    context.results().setFullscreen(fullscreen_);
    context.results().setLargestWidth(bounds_.largestWidth);
    context.results().setLargestHeight(bounds_.largestHeight);
    context.results().setResized(bounds_.resized);
    context.results().setRefreshMillihertz(composition_.refreshMillihertz);
    context.results().setSlowestRefreshMillihertz(composition_.slowestRefreshMillihertz);
    context.results().setHeadroom(composition_.headroom);
    describe(composition_, context.results().initColor());
    context.reply();
  }

  // What a ColorDescription says, or nothing for one that says what this does not know.
  static std::optional<Description> descriptionOf(::ColorDescription::Reader reader) {
    namespace color = desktop::display::color;
    Description description;
    if (reader.isPreferred()) {
      description.preferred = true;
      return description;
    }
    auto described = reader.getDescribed();
    auto primaries = described.getPrimaries();
    if (primaries.isPreferred()) {
      description.preferred = true;
    } else if (primaries.isCustom()) {
      auto chromaticities = primaries.getCustom();
      auto point = [](::Chromaticity::Reader at) { return color::Point{at.getX(), at.getY()}; };
      description.custom =
          color::Primaries{point(chromaticities.getRed()), point(chromaticities.getGreen()),
                           point(chromaticities.getBlue()), point(chromaticities.getWhite())};
    } else {
      switch (primaries.getNamed()) {
      case ::ColorPrimaries::SRGB:
        description.named = color::Named::kSrgb;
        break;
      case ::ColorPrimaries::DISPLAY_P3:
        description.named = color::Named::kDisplayP3;
        break;
      case ::ColorPrimaries::ADOBE_RGB:
        description.named = color::Named::kAdobeRgb;
        break;
      case ::ColorPrimaries::BT2020:
        description.named = color::Named::kBt2020;
        break;
      default:
        return std::nullopt;
      }
    }
    auto transfer = described.getTransfer();
    switch (transfer.which()) {
    case ::ColorDescription::Described::Transfer::SRGB:
      description.transfer = Description::Transfer::kSrgb;
      break;
    case ::ColorDescription::Described::Transfer::LINEAR:
      description.transfer = Description::Transfer::kLinear;
      break;
    case ::ColorDescription::Described::Transfer::GAMMA22:
      description.transfer = Description::Transfer::kGamma22;
      break;
    case ::ColorDescription::Described::Transfer::BT1886:
      description.transfer = Description::Transfer::kBt1886;
      break;
    case ::ColorDescription::Described::Transfer::PARAMETRIC: {
      auto parameters = transfer.getParametric();
      if (parameters.size() != 7) {
        return std::nullopt;
      }
      description.transfer = Description::Transfer::kParametric;
      for (unsigned index = 0; index < 7; ++index) {
        description.parameters[index] = parameters[index];
      }
      break;
    }
    case ::ColorDescription::Described::Transfer::PQ:
      description.transfer = Description::Transfer::kPq;
      description.referenceWhite = transfer.getPq().getReferenceWhite();
      description.peak = transfer.getPq().getPeak();
      break;
    case ::ColorDescription::Described::Transfer::HLG:
      description.transfer = Description::Transfer::kHlg;
      description.referenceWhite = transfer.getHlg().getReferenceWhite();
      description.peak = transfer.getHlg().getPeak();
      break;
    case ::ColorDescription::Described::Transfer::EXTENDED_SRGB:
      description.transfer = Description::Transfer::kExtendedSrgb;
      description.headroom = transfer.getExtendedSrgb();
      break;
    default:
      return std::nullopt;
    }
    return description;
  }

  desktop::base::Executor &executor_;
  Scene *scene_;
  Buffers &buffers_;
  std::function<void()> wake_;
  Reposition reposition_;
  Recursor recursor_;
  Dialog dialog_;
  Resize resize_;
  Capture capture_;
  Capture keyboard_;
  Repicture repicture_;
  Connect connect_;
  Embed embed_;
  Placed placed_;
  Popup popup_;
  PlacePopup placePopup_;
  ShowPopup showPopup_;
  Hud hud_;
  Rectangle caret_;
  std::optional<uint32_t> backdrop_;
  Targets targets_;
  Menu menu_;
  Fullscreen fullscreenRequest_;
  Activate activateRequest_;
  Place placeRequest_;
  Report report_;
  Remember remember_;
  Sleeping sleeping_;
  ClipboardHost *clipboard_;
  std::function<bool()> clipboardGate_;

  // Whether the window's program may use the clipboard now (setClipboardGate).
  bool mayUseClipboard() const { return !clipboardGate_ || clipboardGate_(); }

  // Goes with this. The window goes as its channel closes, even with a call on it waiting, so a
  // handler that waits for something besides this looks whether it is still there before it uses
  // it again.
  std::shared_ptr<const void> life_ = std::make_shared<int>();
  FileCheck fileCheck_;
  Drag drag_;
  AcceptDrag acceptDrag_;
  Dropped dropped_;
  std::function<void()> cancelDrag_;
  uint32_t identifier_;
  std::string title_;
  std::vector<desktop::window::Command> commands_;

  // Null until setPayer, which every window the compositor makes for a client gets, and for a
  // window of a connection with no payer, whose buffers the compositor pays for.
  std::shared_ptr<const desktop::base::Process> payer_;
  // Rebuilds captions, including the visible caption when this window is a hidden tab.
  std::function<void()> redecorate_;

  uint32_t width_ = 0;
  uint32_t height_ = 0;
  uint32_t scale_ = kUnitScale;
  bool fullscreen_ = false;
  Bounds bounds_;
  uint32_t generation_ = 0;

  std::vector<Storage> storage_;
  // Whether it has been refused a buffer for having too many (roomFor).
  bool refusedRoom_ = false;
  uint32_t nextBuffer_ = 1;

  // Whether this serves a surface embedded in a window (serveEmbedded); and, for a window, the
  // surfaces it has embedded, where its commits have placed them, and where it has asked for them
  // to go with its next commit.
  bool embedded_ = false;
  std::vector<uint32_t> surfaces_;
  std::vector<std::pair<uint32_t, Rectangle>> placements_;
  std::vector<std::pair<uint32_t, Rectangle>> staged_;
  uint32_t showing_ = 0;
  uint32_t showingScale_ = kUnitScale;
  // The shown commit said its translucent buffer is opaque around the surfaces embedded in it.
  bool opaqueAround_ = false;

  // Its window is another service's now (retire).
  bool retired_ = false;
  // What the window's pixels are, as setColor last said for a commit that has been shown, and what
  // that is on its output; and what it said since, for the next commit.
  Description description_;
  Colors colors_;
  std::optional<Description> stagedColor_;
  // What converts video samples made into pixels on the CPU from those colors to the output's.
  mutable std::unique_ptr<desktop::drawing::Cube> cube_;
  Composition composition_;
  mutable ToneMaps toneMaps_;

  std::vector<ConfigureContext> configuring_;
  std::vector<Pending> committing_;
  // Answered commits whose passes have not yet reached the display, oldest first.
  std::vector<Answered> answered_;

  // The newest input time a presented frame has carried, so each input is measured once.
  uint64_t measured_ = 0;
  // The held commit's fence, while one is awaited.
  std::shared_ptr<Fence> fence_;
  // Told when a commit's time is known (setTimed).
  std::function<void()> timed_;
  // Gives the latest refresh of the window's output (setRefreshed).
  std::function<uint64_t()> refreshed_;
  // The last commit's number, and the newest whose pass reached the display, with when, or zero
  // if it was not shown.
  uint64_t serial_ = 0;
  uint64_t shownSerial_ = 0;
  uint64_t shownAt_ = 0;

  std::deque<desktop::compositor::Event> input_;
  std::vector<InputContext> reading_;

  // Whether this window may offer its controls, whether it has, the Window.automation waiting for
  // a program to ask, and the ends of channels programs asked for that it has not yet taken.
  bool automatable_ = false;
  bool offered_ = false;
  std::function<void()> offeredHeard_;
  std::optional<AutomationContext> offering_;
  std::deque<desktop::base::Channel> asked_;
  bool focused_ = false;
  bool captured_ = false;
  bool keyboardCaptured_ = false;
  bool shown_ = true;
};
} // namespace desktop::compositor
