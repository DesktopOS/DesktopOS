#include "include/core/SkImage.h"
#include "include/core/SkPixmap.h"
#include <base/channel.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <chrono>
#include <exception>
#include <keyboard.capnp.h>
#include <loader.rpc.h>
#include <preview.capnp.h>
#include <string_view>
#include <ui/files/preview.h>
#include <ui/host.h>
#include <vector>
#include <window/window.h>

// Decoding a picture, or reading text, in Previewer (apps/previewer/main.cpp) and showing what it
// answers. See library/ui/files.md#previews.
namespace desktop::ui::files {
namespace {

// The format names the helper may answer with; anything else is shown as no format.
constexpr std::string_view kFormats[] = {"PNG",  "JPEG", "WebP", "AVIF", "BMP",
                                         "WBMP", "ICO",  "GIF",  "Text"};

Preview::Status statusOf(::PreviewStatus status) {
  switch (status) {
  case ::PreviewStatus::DECODED:
    return Preview::Status::Decoded;
  case ::PreviewStatus::MISSING:
    return Preview::Status::Missing;
  case ::PreviewStatus::UNKNOWN:
    return Preview::Status::Unknown;
  case ::PreviewStatus::TOO_LARGE:
    return Preview::Status::TooLarge;
  case ::PreviewStatus::FAILED:
    break;
  }
  return Preview::Status::Failed;
}

// The pixels the helper left in `pages`, mapped to be read, as an image that unmaps them when it
// goes; or null when they do not hold what the answer says they do. The pages hold only pixels, so
// the layout is the answer's, checked against their size.
sk_sp<SkImage> mapped(base::PagesetRef pages, uint32_t width, uint32_t height, uint32_t rowBytes,
                      uint32_t largestWidth, uint32_t largestHeight) {
  ObjectInfo about{};
  if (base::objectInfo(pages.handle(), &about) != SystemCallError::kSuccess ||
      about.type != ObjectType::kPageset) {
    return nullptr;
  }
  auto size = static_cast<size_t>(about.pageset.size);
  if (width == 0 || height == 0 || width > largestWidth || height > largestHeight ||
      rowBytes < static_cast<uint64_t>(width) * 4 ||
      static_cast<uint64_t>(rowBytes) * height > size) {
    return nullptr;
  }

  // Kept by the image, whose going releases the reservation and the mapping with it.
  auto mapping = std::make_unique<base::Vmar>();
  uintptr_t address = 0;
  try {
    *mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
    address = mapping->map(pages, size, MemoryPermissions::kRead, MemoryCache::kWriteBack, 0,
                           mapping->start());
  } catch (const std::exception &) {
    return nullptr;
  }
  SkPixmap pixels(SkImageInfo::MakeN32Premul(static_cast<int>(width), static_cast<int>(height)),
                  reinterpret_cast<const void *>(address), rowBytes);
  auto *held = mapping.release();
  auto image = SkImages::RasterFromPixmap(
      pixels, [](const void *, void *context) { delete static_cast<base::Vmar *>(context); }, held);
  if (!image) {
    delete held;
  }
  return image;
}

// The `length` bytes of text at the start of `pages`, or empty when the pages do not hold that
// many, or it is more than a preview is given.
std::string textOf(base::PagesetRef pages, uint32_t length) {
  ObjectInfo about{};
  if (base::objectInfo(pages.handle(), &about) != SystemCallError::kSuccess ||
      about.type != ObjectType::kPageset || length == 0 || length > kLargestPreviewText ||
      length > about.pageset.size) {
    return {};
  }
  auto size = static_cast<size_t>(about.pageset.size);
  try {
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
    auto address = mapping.map(pages, size, MemoryPermissions::kRead, MemoryCache::kWriteBack, 0,
                               mapping.start());
    return std::string(reinterpret_cast<const char *>(address), length);
  } catch (const std::exception &) {
    return {};
  }
}
} // namespace

// A helper started for a decode: ended if it has not answered by the deadline, or when another
// decode or stop() ends it.
struct Previewer::Running {
  base::Process process;
  base::Timer timer = base::Timer::create();
  bool answered = false;
  bool ended = false;

  void end() {
    if (ended || answered) {
      return;
    }
    ended = true;
    try {
      if (process.valid()) {
        process.terminate(1);
      }
    } catch (const std::exception &) {
    }
  }
};

Previewer::Previewer(base::Executor &executor) : executor_(executor) {}
Previewer::~Previewer() { stop(); }

void Previewer::stop() {
  ++generation_;
  if (auto running = std::exchange(running_, nullptr)) {
    running->end();
    // Ends its watchdog's wait at once.
    running->timer.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
  }
}

base::Async<Preview> Previewer::decode(std::string path, uint32_t width, uint32_t height) {
  stop();
  auto generation = generation_;
  Preview preview;

  capnp::MallocMessageBuilder builder;
  auto request = builder.initRoot<::PreviewRequest>();
  request.setPath(path.c_str());
  request.setWidth(width);
  request.setHeight(height);
  base::ChannelPair pair;
  try {
    pair = base::Channel::create();
    auto flat = capnp::messageToFlatArray(builder);
    pair.first.write(flat.begin(), flat.size() * sizeof(capnp::word));
  } catch (const std::exception &) {
    co_return preview;
  }

  auto opened = co_await base::openService(executor_, "loader");
  // Overtaken already, as a selection moving quickly overtakes each decode but the last: nothing is
  // started for it.
  if (generation != generation_) {
    preview.status = Preview::Status::Stopped;
    co_return preview;
  }
  if (!opened.ok()) {
    base::logWarning("A preview was not decoded, as the Loader is unavailable (%ld).",
                     static_cast<long>(opened.status()));
    co_return preview;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Loader::kInterfaceId);
  rpc::Loader::Client loader(transport);
  transport.start();
  auto launch = loader.launchRequest();
  launch.setName(kPreviewerProgram);
  launch.initArguments(1).set(0, "Previewer");
  // Nothing but the one file, to read; not even the log.
  auto restriction = launch.initRestriction();
  restriction.initUses(1).set(0, "vfs");
  restriction.setView(true);
  auto view = restriction.initFiles(1);
  view[0].setPath(path.c_str());
  view[0].setWrite(false);
  launch.initHandleIds(1).set(0, kPreviewStartupHandle);
  launch.handles.handles.emplace_back(
      base::OwnedHandle(Handle(static_cast<uint64_t>(pair.second.release()))));
  auto launched = co_await launch.send();
  transport.stop();
  // A file outside what this program sees is not there to it.
  if (launched.status() == SystemCallError::kNotFound ||
      launched.status() == SystemCallError::kAccessDenied) {
    preview.status = Preview::Status::Missing;
    co_return preview;
  }
  if (!launched.ok()) {
    base::logWarning("Previewer could not be started (%ld).", static_cast<long>(launched.status()));
    co_return preview;
  }

  auto running = std::make_shared<Running>();
  running->process = launched.handles.process.take();
  // Another decode, or stop(), came while this one started it.
  if (generation != generation_) {
    running->end();
    preview.status = Preview::Status::Stopped;
    co_return preview;
  }
  running_ = running;

  running->timer.set(base::deadlineAfter(std::chrono::microseconds(kTimeout)));
  executor_.spawn([](base::Executor &executor, std::shared_ptr<Running> running) -> base::Task {
    (void)co_await base::Awaitable(executor, running->timer.handle());
    if (!running->answered && !running->ended) {
      base::logWarning("Previewer did not answer in time, and was ended.");
      running->end();
    }
  }(executor_, running));

  auto waited = co_await base::Awaitable(executor_, pair.first.handle());
  std::vector<capnp::word> words(65536 / sizeof(capnp::word));
  auto size = words.size() * sizeof(capnp::word);
  HandleInfo handles[1]{};
  size_t count = 1;
  bool read = false;
  try {
    read = (waited == SystemCallError::kSuccess) &&
           pair.first.tryRead(words.data(), &size, handles, &count);
  } catch (const std::exception &) {
  }
  auto stopped = running->ended && generation != generation_;
  running->answered = true;
  running->timer.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
  if (running_ == running) {
    running_.reset();
  }
  // Whatever it carried is closed with these, whether it is used or not.
  base::OwnedHandle carried(read && count ? handles[0].handle : Handle());
  if (!read) {
    preview.status = stopped ? Preview::Status::Stopped : Preview::Status::Failed;
    co_return preview;
  }

  // What the helper says is checked as anything from outside the program is.
  try {
    capnp::FlatArrayMessageReader reader(kj::arrayPtr(words.data(), size / sizeof(capnp::word)));
    auto answer = reader.getRoot<::PreviewAnswer>();
    std::string_view format(answer.getFormat().cStr());
    for (auto known : kFormats) {
      if (format == known) {
        preview.format = format;
      }
    }
    preview.width = answer.getWidth();
    preview.height = answer.getHeight();
    preview.status = statusOf(answer.getStatus());
    if (preview.status == Preview::Status::Decoded) {
      if (count == 1 && handles[0].type == ObjectType::kPageset) {
        base::PagesetRef pages(PagesetHandle(static_cast<uint64_t>(carried.handle())));
        if (preview.format == "Text") {
          preview.text = textOf(pages, answer.getText());
          preview.partial = answer.getPartial();
        } else {
          preview.image = mapped(pages, answer.getPixelWidth(), answer.getPixelHeight(),
                                 answer.getRowBytes(), width, height);
        }
      }
      if (!preview.image && preview.text.empty()) {
        preview.status = Preview::Status::Failed;
      }
    }
  } catch (const std::exception &) {
    preview = Preview();
  }
  co_return preview;
}

namespace {
base::Async<bool> decodeInto(Previewer &previewer, PreviewWindow *window, std::weak_ptr<bool> token,
                             std::string path, uint32_t width, uint32_t height, uint64_t request) {
  auto preview = co_await previewer.decode(std::move(path), width, height);
  if (auto alive = token.lock(); alive && *alive) {
    window->decoded(request, std::move(preview));
  }
  co_return true;
}
} // namespace

void decode(Previewer &previewer, WindowHost &host, PreviewWindow &window, const Lifetime &owner,
            std::string path, uint32_t width, uint32_t height, uint64_t request) {
  host.perform(
      [&previewer, window = &window, token = owner.token(), path = std::move(path), width, height,
       request] { return decodeInto(previewer, window, token, path, width, height, request); });
}

// Escape closes the window, which never has the keyboard, so its owner hears the key for it.
bool PreviewWindow::accept(const window::Event &event) {
  if (!shown_ || event.kind != window::Input::kKey ||
      event.key != static_cast<uint16_t>(::Key::ESCAPE) ||
      event.keyAction == static_cast<uint8_t>(::KeyAction::RELEASE)) {
    return false;
  }
  close();
  return true;
}
} // namespace desktop::ui::files
