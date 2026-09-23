#pragma once
#include "scene.h"
#include "seat.h"
#include <base/log.h>
#include <base/pageset.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <deque>
#include <functional>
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
    const uint32_t *pixels = nullptr;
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
  // Where an overlay may put itself, or nothing for a window whose place is not its own. It takes
  // the rectangle the client asked for and answers with the one it was granted, in logical units.
  //
  // A callback rather than a pointer back to the Screen: what this needs is one question answered,
  // and the Screen is a type this header does not see.
  using Reposition = std::function<bool(int32_t &, int32_t &, uint32_t &, uint32_t &)>;

  // Which cursor this window's content wants, by name. False for a name there is no cursor for.
  // A callback for the reason Reposition is one: the cursors and the pointer are the Screen's.
  using Recursor = std::function<bool(std::string_view)>;

  // The longest cursor name a client may send. Longer than any name in the set, and short enough
  // that holding one per window costs nothing.
  static constexpr size_t kMaximumCursorName = 64;

  WindowService(Scene &scene, std::function<void()> wake, uint32_t identifier, std::string title,
                Reposition reposition = {}, Recursor recursor = {})
      : scene_(scene), wake_(std::move(wake)), reposition_(std::move(reposition)),
        recursor_(std::move(recursor)), identifier_(identifier), title_(std::move(title)) {}

  uint32_t identifier() const { return identifier_; }
  const std::string &title() const { return title_; }

  // What this window was last told to be. The generation moves only when one of the other three
  // does, so a client that passes back what it drew for is asking about a real change.
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  uint32_t scale() const { return scale_; }
  uint32_t generation() const { return generation_; }

  // Says it is a different size or density now. Nothing happens when it is neither.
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

  // Marks the commits whose damage the pass about to run has taken. One arriving after this is the
  // next pass's, and answering it with this one would be telling a client its frame is on the
  // screen before it has been drawn.
  void carry() {
    for (auto &pending : committing_) {
      pending.carried = true;
    }
  }

  // Asks the client to close, once. A request and not an order: the window is the client's until
  // its channel closes, and nothing here forces one that does not answer. A client that ignores it
  // keeps its window, which is the honest cost of the client owning what it draws in.
  void close() {
    if (closing_) {
      return;
    }

    closing_ = true;

    desktop::compositor::Event event;
    event.kind = desktop::compositor::Input::kClose;
    post(event);
  }

  // Queues one event, and answers a read that was waiting for one.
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

  // Answers those, now that what they drew is on the screen.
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
      // Kept, which is what keeping the call pending is -- exactly as a console keeps a read.
      reading_.push_back(std::move(context));
      co_return;
    }

    answer(context);
    co_return;
  }

  desktop::base::rpc::Handled configure(ConfigureContext context) override {
    // A client that is behind is told at once, and one that is not waits. The generation rather
    // than a subscription, for the reason Display.watch gives: there is nowhere to keep what a
    // particular client has been told that is not the client.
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

    // What was granted, which the caller compares against what it asked for. The size it will
    // draw into arrives separately, through configure, because the reposition may have changed it.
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
      buffer.pixels = reinterpret_cast<const uint32_t *>(
          buffer.mapping.map(buffer.pages, extent, desktop::MemoryPermissions::kReadWrite,
                             desktop::MemoryCache::kWriteBack, 0, buffer.mapping.start()));

      // The client's own handle to the same pages. It may write them, and it may not shrink them:
      // a pageset only ever grows, so the size answered here is the size this keeps reading.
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

    scene_.show(identifier_, {buffer->pixels, buffer->width, buffer->height, buffer->stride,
                              pending.context.params().getScale()});

    // A window showing its first frame has all of itself to show. After that a commit says which
    // of its pixels changed, and a client that changed none has committed a frame that looks like
    // the last one -- which is a thing to answer, not a thing to draw.
    if (first) {
      scene_.damageWindow(identifier_, {0, 0, buffer->width, buffer->height});
    } else {
      for (auto damage : pending.context.params().getDamage()) {
        scene_.damageWindow(identifier_,
                            {damage.getX(), damage.getY(), damage.getWidth(), damage.getHeight()});
      }
    }

    committing_.push_back(std::move(pending));

    // Not awaited. A handler that suspended here would be a frame holding a context whose server
    // the client can close from under it, and there is nothing for the caller to learn from this
    // coroutine that the reply does not already carry.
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

      // The one place the seat's numbers become the device classes' enums again. Which of the two
      // `code` holds is what the kind says.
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
