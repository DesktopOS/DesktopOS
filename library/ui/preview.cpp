#include "filetypes.h"
#include "include/core/SkImage.h"
#include "include/core/SkPixmap.h"
#include <algorithm>
#include <base/channel.h>
#include <base/clock.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <charconv>
#include <chrono>
#include <display/color.h>
#include <drawing/raster.h>
#include <exception>
#include <filesystem/name.h>
#include <functional>
#include <keyboard.capnp.h>
#include <loader.rpc.h>
#include <optional>
#include <preview.capnp.h>
#include <preview.rpc.h>
#include <string_view>
#include <ui/files/preview.h>
#include <ui/host.h>
#include <ui/image.h>
#include <vector>
#include <window/window.h>

// Showing a file through Previewer (apps/previewer/main.cpp), which decodes it, and showing what it
// answers in a pane. See library/ui/files.md#previews.
namespace desktop::ui::files {
namespace {

// The longest format name the helper may answer with, which must be printable ASCII, such as "PNG"
// or "tar archive, gzip"; anything else is shown as no format.
constexpr size_t kLongestFormat = 40;

bool printable(std::string_view text) {
  return std::all_of(text.begin(), text.end(),
                     [](char character) { return character >= 0x20 && character < 0x7f; });
}

// The most of a title shown, in bytes.
constexpr size_t kLongestTitle = 200;

// The pixels decoded for a window whose screen the compositor has not yet described.
constexpr uint32_t kUnknownScreenWidth = 3840, kUnknownScreenHeight = 2160;

// The type the registry gives `path`'s extension (services/open.md#file-types), which says what a
// preview's helper may reach: a film's, the GPU, to decode it there
// (library/media-proposal.md#security), so that what a file shown for any other reason does to its
// helper cannot reach the GPU, and a film's or recording's, media extensions
// (library/media/extensions.md). A film named otherwise is decoded on the processor, and only with
// the system's own decoders.
std::string typeNamed(std::string_view path) { return fileTypes().byExtension(path); }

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
  case ::PreviewStatus::LOCKED:
    return Preview::Status::Locked;
  case ::PreviewStatus::FAILED:
    break;
  }
  return Preview::Status::Failed;
}

Preview::Kind kindOf(::PreviewKind kind) {
  switch (kind) {
  case ::PreviewKind::ANIMATION:
    return Preview::Kind::Animation;
  case ::PreviewKind::TEXT:
    return Preview::Kind::Text;
  case ::PreviewKind::FONT:
    return Preview::Kind::Font;
  case ::PreviewKind::DOCUMENT:
    return Preview::Kind::Document;
  case ::PreviewKind::SOUND:
    return Preview::Kind::Sound;
  case ::PreviewKind::LISTING:
    return Preview::Kind::Listing;
  case ::PreviewKind::CARRIED:
    return Preview::Kind::Carried;
  case ::PreviewKind::VIDEO:
    return Preview::Kind::Video;
  case ::PreviewKind::PICTURE:
    break;
  }
  return Preview::Kind::Picture;
}

// The space `pixels` are in: the one their primaries make with sRGB's curve, or sRGB's.
sk_sp<SkColorSpace> spaceOf(::PreviewPixels::Reader pixels) {
  if (!pixels.hasPrimaries()) {
    return SkColorSpace::MakeSRGB();
  }
  auto named = pixels.getPrimaries();
  display::color::Primaries primaries{{named.getRedX(), named.getRedY()},
                                      {named.getGreenX(), named.getGreenY()},
                                      {named.getBlueX(), named.getBlueY()},
                                      {named.getWhiteX(), named.getWhiteY()}};
  auto space = display::color::plausible(primaries) ? drawing::spaceOf(primaries) : nullptr;
  return space ? space : SkColorSpace::MakeSRGB();
}

// The pixels the helper left in `pages`, mapped to be read, as an image that unmaps them when it
// goes, in the space they say they are in; or null when they do not hold what the answer says they
// do. The pages hold only pixels, so the layout is the answer's, checked against their size.
sk_sp<SkImage> mapped(base::PagesetRef pages, ::PreviewPixels::Reader pixels, uint32_t largestWidth,
                      uint32_t largestHeight) {
  auto width = pixels.getWidth();
  auto height = pixels.getHeight();
  auto rowBytes = pixels.getRowBytes();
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
  SkPixmap shown(SkImageInfo::MakeN32Premul(static_cast<int>(width), static_cast<int>(height),
                                            spaceOf(pixels)),
                 reinterpret_cast<const void *>(address), rowBytes);
  auto *held = mapping.release();
  auto image = SkImages::RasterFromPixmap(
      shown, [](const void *, void *context) { delete static_cast<base::Vmar *>(context); }, held);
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

// An archive's entries from the lines the helper gave: a type, a size, a time and a path, separated
// by tabs. A line that is not so is left out, and at most kLargestListing are taken.
std::vector<Preview::Entry> entriesOf(std::string_view text) {
  std::vector<Preview::Entry> entries;
  while (!text.empty() && entries.size() < kLargestListing) {
    auto end = text.find('\n');
    auto line = text.substr(0, end);
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    std::string_view fields[4];
    size_t count = 0;
    while (count < 3) {
      auto tab = line.find('\t');
      if (tab == std::string_view::npos) {
        break;
      }
      fields[count++] = line.substr(0, tab);
      line.remove_prefix(tab + 1);
    }
    if (count != 3 || fields[0].size() != 1 || line.empty()) {
      continue;
    }
    fields[3] = line;
    Preview::Entry entry;
    entry.folder = fields[0] == "d";
    entry.path = std::string(fields[3]);
    auto number = [](std::string_view field) -> std::optional<int64_t> {
      int64_t value = 0;
      auto [end, error] = std::from_chars(field.data(), field.data() + field.size(), value);
      if (field.empty() || error != std::errc() || end != field.data() + field.size()) {
        return std::nullopt;
      }
      return value;
    };
    if (auto size = number(fields[1]); size && *size >= 0) {
      entry.size = static_cast<uint64_t>(*size);
    }
    entry.modified = number(fields[2]);
    entries.push_back(std::move(entry));
  }
  return entries;
}

// The helper showing a file: ended if a call to it has not been answered by its deadline, or when
// another file or stop() ends it; for an animation, the frame asked for ahead and when the next
// frame is due.
struct Previewer::Running {
  base::Process process;
  std::unique_ptr<base::rpc::Client> transport;
  base::Timer watchdog = base::Timer::create();
  base::Timer pace = base::Timer::create();
  // Calls made and not yet answered.
  int calling = 0;
  bool ended = false;

  // The size pixels were asked for at, which no frame or page may exceed.
  uint32_t width = 0, height = 0;

  // A document's page count, as the helper answered it, and whether it answered something that
  // plays, a recording or a film, and a film.
  uint32_t pages = 0;
  bool sound = false, video = false;

  // The next frame, asked for when the one before it was given, and when it was asked for; and when
  // it is due.
  std::optional<rpc::Preview::NextFrameSend> coming;
  base::Deadline asked{};
  base::Deadline due{};

  ~Running() {
    if (transport) {
      transport->stop();
    }
  }

  // A call answered within kTimeout of `since`, or the helper is ended; and one answered.
  void call(base::Deadline since) {
    ++calling;
    watchdog.set(since + std::chrono::microseconds(kTimeout));
  }
  void settled() {
    if (--calling == 0) {
      watchdog.set(base::deadlineAfter(std::chrono::hours(24)));
    }
  }

  void end() {
    if (ended) {
      return;
    }
    ended = true;
    try {
      if (process.valid()) {
        process.terminate(1);
      }
    } catch (const std::exception &) {
    }
    // Ends the watchdog's wait, and a frame's, at once.
    watchdog.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
    pace.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
  }
};

bool pictured(std::string_view name) {
  const auto &types = fileTypes();
  auto type = types.byExtension(name);
  if (type == "application/pdf" || types.conforms(type, "image/*")) {
    return true;
  }
  // The documents and books that may carry a picture
  // (library/ui/files.md#documents-that-carry-a-picture), which the registry has no types for.
  constexpr std::string_view kCarrying[] = {".docx", ".xlsx", ".pptx",   ".vsdx", ".odt",
                                            ".ods",  ".odp",  ".odg",    ".epub", ".pages",
                                            ".key",  ".cbz",  ".numbers"};
  auto dot = name.rfind('.');
  return dot != std::string_view::npos &&
         std::ranges::any_of(kCarrying, [&](std::string_view each) {
           return filesystem::sameName(name.substr(dot), each);
         });
}

Previewer::Previewer(base::Executor &executor) : executor_(executor) {}
Previewer::~Previewer() { stop(); }

void Previewer::stop() {
  ++generation_;
  if (auto running = std::exchange(running_, nullptr)) {
    running->end();
  }
}

namespace {
// Ends the helper if a call to it is not answered in time, until it ends.
base::Task watch(base::Executor &executor, std::shared_ptr<void> held, base::TimerRef watchdog,
                 const int *calling, const bool *ended, std::function<void()> end) {
  while (!*ended) {
    (void)co_await base::Awaitable(executor, watchdog.handle());
    if (*ended) {
      break;
    }
    if (*calling) {
      base::logWarning("Previewer did not answer in time, and was ended.");
      end();
      break;
    }
    watchdog.set(base::deadlineAfter(std::chrono::hours(24)));
  }
}
} // namespace

base::Async<Preview> Previewer::decode(std::string path, uint32_t width, uint32_t height,
                                       float scale, bool fill, uint32_t page,
                                       display::color::Primaries primaries) {
  stop();
  auto generation = generation_;
  Preview preview;

  base::ChannelPair pair;
  try {
    pair = base::Channel::create();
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
  base::rpc::Client loaderTransport(executor_, opened.handles.service.take(),
                                    rpc::Loader::kInterfaceId);
  rpc::Loader::Client loader(loaderTransport);
  loaderTransport.start();
  auto launch = loader.launchRequest();
  launch.setName(kPreviewerProgram);
  launch.initArguments(1).set(0, "Previewer");
  // Nothing but the one file, and the system's fonts for a document naming fonts it does not
  // embed, to read, and the audio service; not even the log.
  auto type = typeNamed(path);
  auto film = type.starts_with("video/");
  auto recording = type.starts_with("audio/");
  auto restriction = launch.initRestriction();
  auto uses = restriction.initUses(film ? 3 : 2);
  uses.set(0, "vfs");
  // A recording plays from the helper, which alone has its samples.
  uses.set(1, "audio");
  // A film's may decode it on the GPU, where its launcher may pass that on, and decodes it on the
  // processor otherwise. libva loads the driver with dlopen, which the Loader serves, so it may
  // also start programs, though none able to do more than it. A film's or recording's may read and
  // decode it with media extensions, which the Media service starts restricted to nothing, where
  // its launcher may pass that on too.
  if (film) {
    uses.set(2, "loader");
    auto optional = restriction.initOptional(2);
    optional.set(0, "devices:gpu");
    optional.set(1, "media");
  } else if (recording) {
    restriction.initOptional(1).set(0, "media");
  }
  restriction.setView(true);
  restriction.setMemory(kPreviewerMemory);
  auto view = restriction.initFiles(2);
  view[0].setPath(path.c_str());
  view[0].setWrite(false);
  view[1].setPath(kSystemFonts);
  view[1].setWrite(false);
  launch.initHandleIds(1).set(0, kPreviewStartupHandle);
  launch.handles.handles.emplace_back(
      base::OwnedHandle(Handle(static_cast<uint64_t>(pair.second.release()))));
  auto launched = co_await launch.send();
  loaderTransport.stop();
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
  running->width = width;
  running->height = height;
  // Another decode, or stop(), came while this one started it.
  if (generation != generation_) {
    running->end();
    preview.status = Preview::Status::Stopped;
    co_return preview;
  }
  running_ = running;
  running->transport = std::make_unique<base::rpc::Client>(executor_, std::move(pair.first),
                                                           rpc::Preview::kInterfaceId);
  running->transport->start();
  executor_.spawn(watch(executor_, running, running->watchdog, &running->calling, &running->ended,
                        [running] { running->end(); }));

  rpc::Preview::Client helper(*running->transport);
  auto open = helper.openRequest();
  open.setPath(path.c_str());
  open.setWidth(width);
  open.setHeight(height);
  open.setScale(scale > 0 ? scale : 1);
  open.setFill(fill);
  open.setPage(page);
  if (primaries != display::color::kSrgb) {
    auto named = open.initPrimaries();
    named.setRedX(static_cast<float>(primaries.red.x));
    named.setRedY(static_cast<float>(primaries.red.y));
    named.setGreenX(static_cast<float>(primaries.green.x));
    named.setGreenY(static_cast<float>(primaries.green.y));
    named.setBlueX(static_cast<float>(primaries.blue.x));
    named.setBlueY(static_cast<float>(primaries.blue.y));
    named.setWhiteX(static_cast<float>(primaries.white.x));
    named.setWhiteY(static_cast<float>(primaries.white.y));
  }
  running->call(base::deadlineAfter(std::chrono::nanoseconds(0)));
  auto answered = co_await open.send();
  running->settled();
  if (!answered.ok()) {
    preview.status = running->ended && generation != generation_ ? Preview::Status::Stopped
                                                                 : Preview::Status::Failed;
    co_return preview;
  }

  // What the helper says is checked as anything from outside the program is.
  try {
    auto answer = answered.results();
    std::string_view format(answer.getFormat().cStr());
    if (format.size() <= kLongestFormat && printable(format)) {
      preview.format = format;
    }
    preview.title = answer.getTitle().cStr();
    if (preview.title.size() > kLongestTitle) {
      // Cut where a character begins.
      auto cut = kLongestTitle;
      while (cut > 0 && (static_cast<uint8_t>(preview.title[cut]) & 0xc0) == 0x80) {
        --cut;
      }
      preview.title.resize(cut);
    }
    preview.width = answer.getWidth();
    preview.height = answer.getHeight();
    preview.status = statusOf(answer.getStatus());
    preview.kind = kindOf(answer.getKind());
    preview.scalable = answer.getScalable();
    if (preview.kind == Preview::Kind::Document) {
      preview.pages = answer.getPages();
      running->pages = preview.pages;
      if (answer.getPage() < preview.pages) {
        preview.page = answer.getPage();
      }
    }
    if (preview.kind == Preview::Kind::Sound) {
      preview.artist = answer.getArtist().cStr();
      preview.album = answer.getAlbum().cStr();
      preview.length = answer.getLength();
      for (auto *text : {&preview.artist, &preview.album}) {
        if (text->size() > kLongestTitle) {
          auto cut = kLongestTitle;
          while (cut > 0 && (static_cast<uint8_t>((*text)[cut]) & 0xc0) == 0x80) {
            --cut;
          }
          text->resize(cut);
        }
      }
      running->sound = true;
    }
    if (preview.kind == Preview::Kind::Video) {
      preview.length = answer.getLength();
      running->sound = running->video = true;
    }
    if (preview.status == Preview::Status::Decoded) {
      auto carried = answered.handles.contents.take();
      if (carried.valid()) {
        base::PagesetRef pages(carried.handle());
        if (preview.kind == Preview::Kind::Text) {
          preview.text = textOf(pages, answer.getText());
          preview.partial = answer.getPartial();
        } else if (preview.kind == Preview::Kind::Listing) {
          preview.entries = entriesOf(textOf(pages, answer.getText()));
          preview.partial = answer.getPartial();
        } else {
          auto pixels = answer.getPixels();
          preview.image = mapped(pages, pixels, width, height);
        }
      }
      // A recording need carry no picture, nor an empty archive entries; anything else shows what
      // it carries.
      if (!preview.image && preview.text.empty() && preview.kind != Preview::Kind::Sound &&
          preview.kind != Preview::Kind::Listing) {
        preview.status = Preview::Status::Failed;
      }
    }
    // The second frame is asked for now, to be decoded while the first shows.
    if (preview.status == Preview::Status::Decoded && preview.kind == Preview::Kind::Animation) {
      running->due = base::deadlineAfter(std::chrono::milliseconds(answer.getDuration()));
      running->asked = base::deadlineAfter(std::chrono::nanoseconds(0));
      running->coming.emplace(helper.nextFrameRequest().send());
    }
  } catch (const std::exception &) {
    preview = Preview();
  }
  co_return preview;
}

base::Async<sk_sp<SkImage>> Previewer::page(uint32_t index) {
  auto running = running_;
  if (!running || !running->transport || index >= running->pages) {
    co_return nullptr;
  }
  auto generation = generation_;
  rpc::Preview::Client helper(*running->transport);
  auto request = helper.pageRequest();
  request.setIndex(index);
  running->call(base::deadlineAfter(std::chrono::nanoseconds(0)));
  auto answered = co_await request.send();
  running->settled();
  if (generation != generation_ || !answered.ok()) {
    co_return nullptr;
  }
  try {
    auto answer = answered.results();
    auto carried = answered.handles.contents.take();
    if (statusOf(answer.getStatus()) != Preview::Status::Decoded || !carried.valid()) {
      co_return nullptr;
    }
    auto pixels = answer.getPixels();
    co_return mapped(base::PagesetRef(carried.handle()), pixels, running->width, running->height);
  } catch (const std::exception &) {
    co_return nullptr;
  }
}

namespace {
// A call to a recording's helper that answers promptly, under the watchdog.
template <typename Send> base::Async<bool> answered(Send send) {
  auto response = co_await send;
  co_return response.ok();
}
} // namespace

base::Async<bool> Previewer::play() {
  auto running = running_;
  if (!running || !running->transport || !running->sound) {
    co_return false;
  }
  auto generation = generation_;
  rpc::Preview::Client helper(*running->transport);
  running->call(base::deadlineAfter(std::chrono::nanoseconds(0)));
  auto response = co_await helper.playRequest().send();
  running->settled();
  co_return generation == generation_ &&response.ok() && response.results().getPlayed();
}

base::Async<bool> Previewer::pause() {
  auto running = running_;
  if (!running || !running->transport || !running->sound) {
    co_return false;
  }
  rpc::Preview::Client helper(*running->transport);
  running->call(base::deadlineAfter(std::chrono::nanoseconds(0)));
  auto ok = co_await answered(helper.pauseRequest().send());
  running->settled();
  co_return ok;
}

base::Async<bool> Previewer::seek(uint64_t milliseconds) {
  auto running = running_;
  if (!running || !running->transport || !running->sound) {
    co_return false;
  }
  rpc::Preview::Client helper(*running->transport);
  auto request = helper.seekRequest();
  request.setPosition(milliseconds);
  running->call(base::deadlineAfter(std::chrono::nanoseconds(0)));
  auto ok = co_await answered(request.send());
  running->settled();
  co_return ok;
}

base::Async<bool> Previewer::volume(float percent) {
  auto running = running_;
  if (!running || !running->transport || !running->sound) {
    co_return false;
  }
  rpc::Preview::Client helper(*running->transport);
  auto request = helper.volumeRequest();
  request.setPercent(percent);
  running->call(base::deadlineAfter(std::chrono::nanoseconds(0)));
  auto ok = co_await answered(request.send());
  running->settled();
  co_return ok;
}

base::Async<std::optional<Previewer::Played>> Previewer::playback(uint64_t since) {
  auto running = running_;
  if (!running || !running->transport || !running->sound) {
    co_return std::nullopt;
  }
  auto generation = generation_;
  rpc::Preview::Client helper(*running->transport);
  auto request = helper.playbackRequest();
  request.setSince(since);
  // Not under the watchdog: it answers when something changes, which may be never.
  auto response = co_await request.send();
  if (generation != generation_ || !response.ok()) {
    co_return std::nullopt;
  }
  auto results = response.results();
  Played played;
  played.generation = results.getGeneration();
  played.playback.position = results.getPosition();
  played.playback.playing = results.getPlaying();
  played.playback.ended = results.getEnded();
  played.playback.showing = results.getShowing();
  co_return played;
}

base::Async<bool> Previewer::present(base::Channel surface) {
  auto running = running_;
  if (!running || !running->transport || !running->video || !surface.valid()) {
    co_return false;
  }
  auto generation = generation_;
  rpc::Preview::Client helper(*running->transport);
  auto request = helper.presentRequest();
  request.handles.surface = std::move(surface);
  running->call(base::deadlineAfter(std::chrono::nanoseconds(0)));
  auto response = co_await request.send();
  running->settled();
  co_return generation == generation_ &&response.ok() && response.results().getPresenting();
}

base::Async<sk_sp<SkImage>> Previewer::nextFrame() {
  auto running = running_;
  if (!running || !running->coming) {
    co_return nullptr;
  }
  auto generation = generation_;
  auto coming = std::move(*running->coming);
  running->coming.reset();
  running->call(running->asked);
  auto answered = co_await coming;
  running->settled();
  if (generation != generation_ || !answered.ok()) {
    co_return nullptr;
  }
  sk_sp<SkImage> image;
  try {
    auto answer = answered.results();
    auto carried = answered.handles.contents.take();
    if (statusOf(answer.getStatus()) != Preview::Status::Decoded || !carried.valid()) {
      co_return nullptr;
    }
    auto pixels = answer.getPixels();
    image = mapped(base::PagesetRef(carried.handle()), pixels, running->width, running->height);
    if (!image) {
      co_return nullptr;
    }
    // The one after it is asked for now, while this one waits to be shown and then shows.
    auto due = running->due;
    if (!answer.getLast()) {
      rpc::Preview::Client helper(*running->transport);
      running->asked = base::deadlineAfter(std::chrono::nanoseconds(0));
      running->coming.emplace(helper.nextFrameRequest().send());
    }
    // A frame that could not be decoded in time is shown at once, and the rest are timed from it.
    running->due = std::max(due, running->asked) + std::chrono::milliseconds(answer.getDuration());
    running->pace.set(due);
  } catch (const std::exception &) {
    co_return nullptr;
  }
  (void)co_await base::Awaitable(executor_, running->pace.handle());
  if (generation != generation_) {
    co_return nullptr;
  }
  co_return image;
}

namespace {
// Plays a recording or film and gives the pane where it has got to, until the previewer moves on.
base::Async<bool> follow(Previewer &previewer, WindowHost *host, PreviewPane *pane,
                         std::weak_ptr<bool> token, uint64_t request) {
  auto alive = [&token] {
    auto held = token.lock();
    return held && *held;
  };
  // As loud as the pane says, from its first sample.
  (void)co_await previewer.volume(pane->audible());
  if (!alive()) {
    co_return true;
  }
  if (!co_await previewer.play() && alive()) {
    pane->played(request, {.unavailable = true});
    host->invalidate();
  }
  uint64_t since = 0;
  while (auto played = co_await previewer.playback(since)) {
    if (!alive()) {
      break;
    }
    since = played->generation;
    pane->played(request, played->playback);
    host->invalidate();
  }
  co_return true;
}

// Has the helper show a film's pictures on a surface a window embedded beneath its picture, and
// plays it once the first is in place. A window that could not embed one, or a helper that refused
// it, is an error: the film is not played, and the pane says it cannot be.
base::Task offered(Previewer &previewer, WindowHost *host, PreviewPane *pane,
                   std::weak_ptr<bool> token, uint64_t request, std::shared_ptr<bool> playing,
                   base::Channel surface) {
  auto alive = [&token] {
    auto held = token.lock();
    return held && *held;
  };
  auto embedded = surface.valid();
  auto presenting = embedded && co_await previewer.present(std::move(surface));
  // Another file is shown now, or the owner has gone.
  if (!alive() || !pane->shows(request)) {
    co_return;
  }
  if (!presenting) {
    base::logError(embedded ? "Previewer refused the surface to show a film on."
                            : "A window could not embed a surface to show a film on.");
    pane->embed(request, nullptr);
    pane->played(request, {.unavailable = true});
    host->invalidate();
    co_return;
  }
  // A surface in another window, as the picture moved there, goes on from where the film is.
  if (!std::exchange(*playing, true)) {
    co_await follow(previewer, host, pane, token, request);
  }
}

// How a file is decoded for `host`'s window: at its scale, in the space it draws in, and at as many
// pixels as its screen has where `decoding` says none.
struct Target {
  Decoding decoding;
  float scale = 1;
  display::color::Primaries primaries = display::color::kSrgb;
};

Target targetOf(WindowHost &host, Decoding decoding) {
  const auto &configuration = host.window().configuration();
  auto configured = configuration.scale ? configuration.scale : window::kUnitScale;
  Target target;
  target.scale = static_cast<float>(configured) / static_cast<float>(window::kUnitScale);
  // As many pixels as the screen has, as the most a window there may show, or a 4K screen's before
  // the compositor has said.
  if (decoding.width == 0 || decoding.height == 0) {
    decoding.width = configuration.largestWidth
                         ? window::pixelsFor(configuration.largestWidth, configured)
                         : kUnknownScreenWidth;
    decoding.height = configuration.largestHeight
                          ? window::pixelsFor(configuration.largestHeight, configured)
                          : kUnknownScreenHeight;
  }
  target.decoding = decoding;
  // In the space the window draws in, where its output composes wide, so a picture keeps its
  // gamut; one shown after the window moves to another output is converted as it is drawn.
  target.primaries = configuration.colorPrimaries;
  return target;
}

// Gives the pane what `previewer` decoded, then an animation's frames as each is due, or plays a
// recording and gives where it has got to, until the previewer moves on. A film plays once the
// window laying out its picture has embedded a surface beneath it for the helper to show it on.
base::Async<bool> presentInto(Previewer &previewer, WindowHost *host, PreviewPane *pane,
                              std::weak_ptr<bool> token, uint64_t request, Preview preview) {
  auto alive = [&token] {
    auto held = token.lock();
    return held && *held;
  };
  auto decoded = preview.status == Preview::Status::Decoded;
  auto animated = decoded && preview.kind == Preview::Kind::Animation;
  auto video = decoded && preview.kind == Preview::Kind::Video;
  auto sound = decoded && preview.kind == Preview::Kind::Sound;
  pane->decoded(request, std::move(preview));
  if (video) {
    // In whichever window lays out the pane's picture: the preview window's own, not its owner's.
    auto embedded = std::make_shared<Embedded>();
    auto playing = std::make_shared<bool>(false);
    embedded->offer = [&previewer, host, pane, token, request, playing](base::Channel surface) {
      previewer.executor().spawn(
          offered(previewer, host, pane, token, request, playing, std::move(surface)));
    };
    pane->embed(request, std::move(embedded));
    host->invalidate();
    co_return true;
  }
  if (sound) {
    // A recording plays as it is shown, and the pane follows it.
    host->invalidate();
    co_return co_await follow(previewer, host, pane, token, request);
  }
  if (!animated) {
    co_return true;
  }
  host->invalidate();
  while (auto frame = co_await previewer.nextFrame()) {
    if (!alive()) {
      break;
    }
    pane->frame(request, std::move(frame));
    host->invalidate();
  }
  co_return true;
}

base::Async<bool> decodeInto(Previewer &previewer, WindowHost *host, PreviewPane *pane,
                             std::weak_ptr<bool> token, std::string path, Decoding decoding,
                             uint64_t request) {
  auto alive = [&token] {
    auto held = token.lock();
    return held && *held;
  };
  if (decoding.settle) {
    // Each step of a resize asks again, superseding this, so only the last decodes.
    auto timer = base::Timer::create();
    timer.set(base::deadlineAfter(std::chrono::microseconds(kSettle)));
    (void)co_await base::Awaitable(previewer.executor(), timer.handle());
    if (!alive() || !pane->wants(request)) {
      co_return true;
    }
  }
  // Read once the wait is over, so the window's screen and space are the latest.
  auto target = targetOf(*host, decoding);
  auto preview = co_await previewer.decode(
      std::move(path), target.decoding.width, target.decoding.height, target.scale,
      target.decoding.fill, target.decoding.page, target.primaries);
  if (!alive()) {
    co_return true;
  }
  co_return co_await presentInto(previewer, host, pane, token, request, std::move(preview));
}
} // namespace

namespace {
base::Async<bool> askInto(Previewer &previewer, PreviewPane *pane, std::weak_ptr<bool> token,
                          uint64_t request, Asking asking) {
  auto alive = [&token] {
    auto held = token.lock();
    return held && *held;
  };
  switch (asking.kind) {
  case Asking::Kind::Page: {
    auto image = co_await previewer.page(asking.page);
    if (alive()) {
      pane->paged(request, asking.page, std::move(image));
    }
    break;
  }
  case Asking::Kind::Play:
    if (!co_await previewer.play() && alive()) {
      pane->played(request, {.unavailable = true});
    }
    break;
  case Asking::Kind::Pause:
    (void)co_await previewer.pause();
    break;
  case Asking::Kind::Seek:
    (void)co_await previewer.seek(asking.position);
    break;
  case Asking::Kind::Volume:
    (void)co_await previewer.volume(asking.volume);
    break;
  }
  co_return true;
}
} // namespace

void ask(Previewer &previewer, WindowHost &host, PreviewPane &pane, const Lifetime &owner,
         uint64_t request, Asking asking) {
  host.perform([&previewer, pane = &pane, token = owner.token(), request, asking] {
    return askInto(previewer, pane, token, request, asking);
  });
}

void decode(Previewer &previewer, WindowHost &host, PreviewPane &pane, const Lifetime &owner,
            std::string path, Decoding decoding, uint64_t request) {
  host.perform([&previewer, host = &host, pane = &pane, token = owner.token(),
                path = std::move(path), decoding, request] {
    return decodeInto(previewer, host, pane, token, path, decoding, request);
  });
}

base::Async<Preview> decodeAhead(Previewer &previewer, WindowHost &host, std::string path,
                                 Decoding decoding) {
  auto target = targetOf(host, decoding);
  co_return co_await previewer.decode(std::move(path), target.decoding.width,
                                      target.decoding.height, target.scale, target.decoding.fill,
                                      target.decoding.page, target.primaries);
}

void present(Previewer &previewer, WindowHost &host, PreviewPane &pane, const Lifetime &owner,
             uint64_t request, Preview preview) {
  host.perform([&previewer, host = &host, pane = &pane, token = owner.token(), request,
                preview = std::move(preview)]() mutable {
    return presentInto(previewer, host, pane, token, request, std::move(preview));
  });
}

// Escape leaves full screen, or closes the window, which never has the keyboard, so its owner hears
// the key for it.
bool PreviewWindow::accept(const window::Event &event) {
  if (!shown_ || event.kind != window::Input::kKey ||
      event.key != static_cast<uint16_t>(::Key::ESCAPE) ||
      event.keyAction == static_cast<uint8_t>(::KeyAction::RELEASE)) {
    return false;
  }
  if (full_) {
    fullscreen(false);
  } else {
    close();
  }
  return true;
}
} // namespace desktop::ui::files
