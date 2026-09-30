#pragma once
#include "scene.h"
#include "seat.h"
#include <base/log.h>
#include <base/pageset.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <deque>
#include <drawing/raster.h>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <window.capnp.h>
#include <window.rpc.h>

namespace desktop::compositor {

// Window protocol and buffer ownership, independent of the display transport.
// wake schedules composition; carry/presented bracket one presentation pass.
class WindowService : public desktop::rpc::Window::Service {
  static constexpr uint32_t kMaximumExtent = 8192;
  static constexpr size_t kMaximumBuffers = 4;
  static constexpr size_t kQueuedInput = 256;

  struct Storage {
    uint32_t identifier = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    size_t extent = 0;

    desktop::base::Pageset pages;
    desktop::base::Vmar mapping;

    // What the Scene draws: the mapping read in place. After the mapping, so it goes first.
    sk_sp<SkImage> image;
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
    }

    return ::InputKind::MOTION;
  }

public:
  // Positions an overlay, or returns false for a window that does not choose its own position.
  // Takes the client's requested logical rectangle and returns the granted one.
  //
  // A callback rather than a pointer to the Screen, whose type this header does not see.
  using Reposition = std::function<bool(int32_t &, int32_t &, uint32_t &, uint32_t &)>;

  // Sets this window's content cursor by name; false for an unknown name. A callback like
  // Reposition, since the cursors and pointer belong to the Screen.
  using Recursor = std::function<bool(std::string_view)>;

  // The longest cursor name a client may send: longer than any name in the set, and short enough
  // that storing one per window costs nothing.
  static constexpr size_t kMaximumCursorName = 64;

  WindowService(Scene &scene, std::function<void()> wake, uint32_t identifier, std::string title,
                Reposition reposition = {}, Recursor recursor = {})
      : scene_(scene), wake_(std::move(wake)), reposition_(std::move(reposition)),
        recursor_(std::move(recursor)), identifier_(identifier), title_(std::move(title)) {}

  uint32_t identifier() const { return identifier_; }
  const std::string &title() const { return title_; }

  // The configuration last sent to this window. The generation changes only when one of the other
  // three fields does, so a client passing back the generation it drew for is asking about a real
  // change.
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  uint32_t scale() const { return scale_; }
  uint32_t generation() const { return generation_; }

  // Handles a new size or density. Does nothing if neither changed.
  void reconfigure(uint32_t width, uint32_t height, uint32_t scale) {
    if (width == width_ && height == height_ && scale == scale_) {
      return;
    }

    width_ = width;
    height_ = height;
    scale_ = scale;
    ++generation_;

    auto waiting = std::move(configuring_);
    configuring_.clear();

    for (auto &context : waiting) {
      answer(context);
    }
  }

  // Marks the commits whose damage the upcoming pass has taken. A commit arriving afterward belongs
  // to the next pass; answering it with this one would tell the client its frame is on screen
  // before it is drawn.
  void carry() {
    for (auto &pending : committing_) {
      pending.carried = true;
    }
  }

  // Asks the client to close, once. A request, not an order: the window belongs to the client until
  // its channel closes, and nothing forces an unresponsive client. A client that ignores it keeps
  // its window.
  void close() {
    if (closing_) {
      return;
    }

    closing_ = true;

    desktop::compositor::Event event;
    event.kind = desktop::compositor::Input::kClose;
    post(event);
  }

  // Queues one event, and completes a read waiting for one.
  void post(const desktop::compositor::Event &event) {
    if (event.kind == desktop::compositor::Input::kFocused) {
      focused_ = true;
    }
    if (event.kind == desktop::compositor::Input::kUnfocused) {
      focused_ = false;
    }
    if (input_.size() == kQueuedInput) {
      input_.clear();
      desktop::compositor::Event recovery;
      recovery.kind = desktop::compositor::Input::kReset;
      input_.push_back(recovery);
      recovery.kind =
          focused_ ? desktop::compositor::Input::kFocused : desktop::compositor::Input::kUnfocused;
      input_.push_back(recovery);
      if (closing_ && event.kind != desktop::compositor::Input::kClose) {
        recovery.kind = desktop::compositor::Input::kClose;
        input_.push_back(recovery);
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

  // Answers those commits, now that their frames are on screen.
  void presented() {
    for (auto pending = committing_.begin(); pending != committing_.end();) {
      if (!pending->carried) {
        ++pending;
        continue;
      }

      auto released =
          pending->context.results().initReleased(static_cast<unsigned>(pending->released.size()));
      for (unsigned index = 0; index < released.size(); ++index) {
        released.set(index, pending->released[index]);
      }

      pending->context.reply();
      pending = committing_.erase(pending);
    }
  }

  desktop::base::rpc::Handled input(InputContext context) override {
    if (!context.params().getCount()) {
      context.results().initEvents(0);
      context.reply();
      co_return;
    }

    if (input_.empty()) {
      // Kept pending, as the console keeps a read.
      reading_.push_back(std::move(context));
      co_return;
    }

    answer(context);
    co_return;
  }

  desktop::base::rpc::Handled configure(ConfigureContext context) override {
    // A client that is behind is answered immediately; one that is current waits. Uses the
    // generation rather than a subscription, as Display.watch does, since only the client knows
    // what it was last told.
    if (context.params().getSince() != generation_) {
      answer(context);
      co_return;
    }

    configuring_.push_back(std::move(context));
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

  desktop::base::rpc::Handled setCursor(SetCursorContext context) override {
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

  desktop::base::rpc::Handled acquire(AcquireContext context) override {
    auto width = context.params().getWidth();
    auto height = context.params().getHeight();

    if (width == 0 || height == 0 || width > kMaximumExtent || height > kMaximumExtent) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    if (buffers_.size() >= kMaximumBuffers) {
      context.fail(desktop::SystemCallError::kNoMemory);
      co_return;
    }

    auto stride = width * static_cast<uint32_t>(sizeof(uint32_t));
    auto extent = static_cast<size_t>(stride) * height;

    Storage buffer;
    buffer.identifier = nextBuffer_++;
    buffer.width = width;
    buffer.height = height;
    buffer.stride = stride;
    buffer.extent = extent;

    desktop::PagesetHandle copy;

    try {
      buffer.pages = desktop::base::PagesetRef::create(extent);
      buffer.pages.alloc(0, extent);
      buffer.mapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, extent);
      auto *pixels = reinterpret_cast<uint32_t *>(
          buffer.mapping.map(buffer.pages, extent, desktop::MemoryPermissions::kReadWrite,
                             desktop::MemoryCache::kWriteBack, 0, buffer.mapping.start()));
      buffer.image = desktop::drawing::borrowRaster({pixels, width, height, stride});
      if (!buffer.image) {
        throw std::runtime_error("no image of its pixels");
      }

      // The client's handle to the same pages. It may write them but cannot shrink them, since a
      // pageset only grows, so the size returned here remains valid.
      copy = buffer.pages
                 .duplicate(desktop::PagesetRights::kTransfer | desktop::PagesetRights::kRead |
                            desktop::PagesetRights::kWrite | desktop::PagesetRights::kObserve)
                 .release();
    } catch (const std::exception &thrown) {
      desktop::base::logWarning("Could not give window %u a %ux%u buffer: %s.", identifier_, width,
                                height, thrown.what());
      context.fail(desktop::SystemCallError::kNoMemory);
      co_return;
    }

    context.results().setBuffer(buffer.identifier);
    context.results().setSize(extent);
    context.results().setStride(stride);
    context.handles.pages = copy;
    buffers_.push_back(std::move(buffer));

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled release(ReleaseContext context) override {
    auto wanted = context.params().getBuffer();

    for (auto entry = buffers_.begin(); entry != buffers_.end(); ++entry) {
      if (entry->identifier != wanted) {
        continue;
      }

      // Keep the displayed buffer and all buffers involved in pending presentation alive.
      bool protectedBuffer = wanted == showing_;
      for (const auto &pending : committing_) {
        for (auto identifier : pending.released) {
          protectedBuffer |= identifier == wanted;
        }
      }
      if (protectedBuffer) {
        context.fail(desktop::SystemCallError::kNotReady);
        co_return;
      }

      buffers_.erase(entry);
      context.reply();
      co_return;
    }

    context.fail(desktop::SystemCallError::kNotFound);
    co_return;
  }

  desktop::base::rpc::Handled commit(CommitContext context) override {
    auto wanted = context.params().getBuffer();
    const auto *buffer = find(wanted);

    if (buffer == nullptr) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    if (context.params().getGeneration() != generation_ || context.params().getScale() == 0) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }
    if (!committing_.empty()) {
      context.fail(desktop::SystemCallError::kNotReady);
      co_return;
    }

    Pending pending{std::move(context), {}, false};

    // The replaced buffer becomes writable only after this commit completes.
    if (showing_ != 0 && showing_ != wanted && find(showing_) != nullptr) {
      pending.released.push_back(showing_);
    }

    auto first = showing_ == 0;
    showing_ = wanted;

    scene_.show(identifier_, {buffer->image, pending.context.params().getScale()});

    // A window's first frame is shown in full. After that, a commit reports which pixels changed,
    // and a commit that changed none is answered without drawing anything.
    if (first) {
      scene_.damageWindow(identifier_, {0, 0, buffer->width, buffer->height});
    } else {
      for (auto damage : pending.context.params().getDamage()) {
        scene_.damageWindow(identifier_,
                            {damage.getX(), damage.getY(), damage.getWidth(), damage.getHeight()});
      }
    }

    committing_.push_back(std::move(pending));

    // Not awaited. A handler suspended here would hold a context whose server the client can close,
    // and this coroutine has nothing to report that the reply does not already carry.
    wake_();
    co_return;
  }

private:
  struct Pending {
    CommitContext context;
    std::vector<uint32_t> released;
    bool carried = false;
  };

  const Storage *find(uint32_t identifier) const {
    for (const auto &buffer : buffers_) {
      if (buffer.identifier == identifier) {
        return &buffer;
      }
    }

    return nullptr;
  }

  void answer(InputContext &context) {
    auto wanted = context.params().getCount();
    auto count = wanted < input_.size() ? wanted : static_cast<uint32_t>(input_.size());
    auto events = context.results().initEvents(count);

    for (uint32_t index = 0; index < count; ++index) {
      const auto &event = input_.front();
      auto built = events[index];

      built.setKind(kindOf(event.kind));
      built.setX(event.x);
      built.setY(event.y);
      built.setScrollVertical(event.scrollVertical);
      built.setScrollHorizontal(event.scrollHorizontal);

      // Converts the seat's numeric codes back to the device classes' enums; the kind says which
      // one `code` holds.
      if (event.kind == desktop::compositor::Input::kKey) {
        built.setKey(static_cast<::Key>(event.code));
        built.setKeyAction(static_cast<::KeyAction>(event.action));
      } else if (event.kind == desktop::compositor::Input::kButton) {
        built.setButton(static_cast<::Button>(event.code));
        built.setButtonAction(static_cast<::ButtonAction>(event.action));
      }

      input_.pop_front();
    }

    context.reply();
  }

  void answer(ConfigureContext &context) {
    context.results().setWidth(width_);
    context.results().setHeight(height_);
    context.results().setScale(scale_);
    context.results().setGeneration(generation_);
    context.reply();
  }

  Scene &scene_;
  std::function<void()> wake_;
  Reposition reposition_;
  Recursor recursor_;
  uint32_t identifier_;
  std::string title_;

  uint32_t width_ = 0;
  uint32_t height_ = 0;
  uint32_t scale_ = kUnitScale;
  uint32_t generation_ = 0;

  std::vector<Storage> buffers_;
  uint32_t nextBuffer_ = 1;
  uint32_t showing_ = 0;

  std::vector<ConfigureContext> configuring_;
  std::vector<Pending> committing_;

  std::deque<desktop::compositor::Event> input_;
  std::vector<InputContext> reading_;
  bool closing_ = false;
  bool focused_ = false;
};
} // namespace desktop::compositor
