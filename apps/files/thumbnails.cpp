/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thumbnails for the icon view
 *   Desktop Files
 **********************************************************/
#include "thumbnails.h"

#include "include/core/SkBitmap.h"
#include "include/core/SkColorSpace.h"
#include <algorithm>
#include <ctime>
#include <sys/stat.h>
#include <utility>
#include <webp/decode.h>
#include <webp/encode.h>

namespace desktop::files {
namespace {
// How much the thumbnails in memory take at most, but for those in view, and what one that is not
// there counts as.
constexpr size_t kMostHeld = 64u << 20;
constexpr size_t kNothingHeld = 256;

// How many files are looked for on disk at a time, so that scrolling on leaves few behind it.
constexpr size_t kLookedAtOnce = 8;

// How many are made at a time, each in a helper of its own.
constexpr unsigned kMakers = 4;

constexpr float kQuality = 80;

SkImageInfo pixelsOf(int width, int height, SkAlphaType alpha) {
  return SkImageInfo::Make(width, height, kBGRA_8888_SkColorType, alpha, SkColorSpace::MakeSRGB());
}

// A picture as pixels of this program's own, with smaller copies of it to draw small icons from.
sk_sp<SkImage> owned(const SkImage &picture) {
  SkBitmap bitmap;
  auto info = pixelsOf(picture.width(), picture.height(), kPremul_SkAlphaType);
  if (!bitmap.tryAllocPixels(info) || !picture.readPixels(nullptr, bitmap.pixmap(), 0, 0)) {
    return nullptr;
  }
  // As the file it is kept as says of it.
  if (SkBitmap::ComputeIsOpaque(bitmap)) {
    bitmap.setAlphaType(kOpaque_SkAlphaType);
  }
  bitmap.setImmutable();
  return bitmap.asImage()->withDefaultMipmaps();
}

bool shows(const ui::files::Preview &preview) {
  using Kind = ui::files::Preview::Kind;
  return preview.status == ui::files::Preview::Status::Decoded && preview.image &&
         (preview.kind == Kind::Picture || preview.kind == Kind::Animation ||
          preview.kind == Kind::Document || preview.kind == Kind::Carried);
}
} // namespace

std::string encodeThumbnail(const SkImage &picture) {
  SkBitmap bitmap;
  auto info = pixelsOf(picture.width(), picture.height(), kUnpremul_SkAlphaType);
  if (!bitmap.tryAllocPixels(info) || !picture.readPixels(nullptr, bitmap.pixmap(), 0, 0)) {
    return {};
  }
  uint8_t *encoded = nullptr;
  auto size =
      WebPEncodeBGRA(static_cast<const uint8_t *>(bitmap.getPixels()), bitmap.width(),
                     bitmap.height(), static_cast<int>(bitmap.rowBytes()), kQuality, &encoded);
  std::string bytes(reinterpret_cast<const char *>(encoded), encoded ? size : 0);
  WebPFree(encoded);
  return bytes;
}

sk_sp<SkImage> decodeThumbnail(std::string_view bytes) {
  const auto *data = reinterpret_cast<const uint8_t *>(bytes.data());
  WebPDecoderConfig config;
  if (!WebPInitDecoderConfig(&config) ||
      WebPGetFeatures(data, bytes.size(), &config.input) != VP8_STATUS_OK ||
      config.input.width > static_cast<int>(kThumbnail) ||
      config.input.height > static_cast<int>(kThumbnail) || config.input.has_animation) {
    return nullptr;
  }
  SkBitmap bitmap;
  if (!bitmap.tryAllocPixels(
          pixelsOf(config.input.width, config.input.height,
                   config.input.has_alpha ? kPremul_SkAlphaType : kOpaque_SkAlphaType))) {
    return nullptr;
  }
  config.output.colorspace = MODE_bgrA;
  config.output.is_external_memory = 1;
  config.output.u.RGBA.rgba = static_cast<uint8_t *>(bitmap.getPixels());
  config.output.u.RGBA.stride = static_cast<int>(bitmap.rowBytes());
  config.output.u.RGBA.size = bitmap.computeByteSize();
  if (WebPDecode(data, bytes.size(), &config) != VP8_STATUS_OK) {
    return nullptr;
  }
  bitmap.setImmutable();
  return bitmap.asImage()->withDefaultMipmaps();
}

Thumbnails::Thumbnails(base::Executor &executor, std::string folder, Options options)
    : executor_(executor), options_(std::move(options)), store_(std::move(folder)) {
  for (unsigned maker = 0; maker < kMakers; ++maker) {
    makers_.push_back(std::make_unique<Making>(executor));
  }
}

Thumbnails::~Thumbnails() { stop(); }

std::shared_ptr<const ui::Thumbnail> Thumbnails::of(const ui::files::Item &item) const {
  auto held = held_.find(item.path);
  return held == held_.end() ? nullptr : held->second.thumbnail;
}

void Thumbnails::want(const std::vector<const ui::files::Item *> &items) {
  if (!running_) {
    return;
  }
  std::vector<Wanted> wanted;
  for (const auto *item : items) {
    if (!item->folder && item->size != 0 && ui::files::pictured(item->name)) {
      wanted.push_back({item->path, {item->size, item->modified}});
    }
  }
  if (wanted == wanted_) {
    return;
  }
  wanted_ = std::move(wanted);
  wantedPaths_.clear();
  for (const auto &each : wanted_) {
    wantedPaths_.insert(each.path);
  }
  std::erase_if(missing_, [this](const auto &each) { return !wants(each.first); });
  for (auto &maker : makers_) {
    if (!maker->path.empty() && !wants(maker->path)) {
      maker->previewer.stop();
    }
  }
  next();
}

void Thumbnails::next() {
  if (!running_ || !ready_) {
    return;
  }
  ++used_;
  for (const auto &wanted : wanted_) {
    if (auto held = held_.find(wanted.path); held != held_.end()) {
      held->second.used = used_;
      if (held->second.version == wanted.version) {
        continue;
      }
    }
    if (looking_.contains(wanted.path) ||
        std::ranges::any_of(makers_, [&](const auto &each) { return each->path == wanted.path; })) {
      continue;
    }
    auto missing = missing_.find(wanted.path);
    if (missing == missing_.end() || missing->second.version != wanted.version) {
      if (looking_.size() < kLookedAtOnce) {
        look(wanted);
      }
      continue;
    }
    auto free = std::ranges::find_if(makers_, [](const auto &each) { return each->path.empty(); });
    if (free != makers_.end()) {
      (*free)->path = wanted.path;
      ++making_;
      executor_.spawn(make(**free, wanted, missing->second.key));
    }
  }
}

void Thumbnails::look(const Wanted &wanted) {
  looking_.insert(wanted.path);
  queue([this, wanted, alive = std::weak_ptr<bool>(alive_)] {
    if (std::lock_guard held(lock_); stopping_) {
      return;
    }
    auto key = keyOf(wanted.path);
    sk_sp<SkImage> picture;
    if (auto bytes = key ? store_.read(*key, std::time(nullptr)) : std::nullopt) {
      picture = decodeThumbnail(*bytes);
    }
    executor_.post([this, alive, wanted, key = std::move(key), picture = std::move(picture)] {
      if (auto living = alive.lock(); living && *living) {
        looked(wanted, key, picture);
      }
    });
  });
}

void Thumbnails::looked(const Wanted &wanted, std::optional<ThumbnailStore::Key> key,
                        sk_sp<SkImage> picture) {
  looking_.erase(wanted.path);
  if (picture) {
    hold(wanted, std::move(picture));
  } else if (wants(wanted.path)) {
    missing_[wanted.path] = {wanted.version, std::move(key)};
  }
  next();
}

base::Task Thumbnails::make(Making &making, Wanted wanted, std::optional<ThumbnailStore::Key> key) {
  auto preview =
      co_await making.previewer.decode(wanted.path, kThumbnail, kThumbnail, 1, /*fill=*/true);
  --making_;
  auto picture = shows(preview) ? owned(*preview.image) : nullptr;
  // The helper stays for what more a preview asks of it until it is stopped.
  making.previewer.stop();
  making.path.clear();
  if (!running_) {
    if (making_ == 0 && options_.idle) {
      options_.idle();
    }
    co_return;
  }
  if (preview.status != ui::files::Preview::Status::Stopped) {
    missing_.erase(wanted.path);
    if (picture && key) {
      queue([this, key = std::move(*key), picture] {
        if (auto bytes = encodeThumbnail(*picture); !bytes.empty()) {
          store_.write(key, bytes, std::time(nullptr));
        }
      });
    }
    hold(wanted, std::move(picture));
  }
  next();
}

void Thumbnails::hold(const Wanted &wanted, sk_sp<SkImage> picture) {
  auto &held = held_[wanted.path];
  bytes_ -= held.bytes;
  held.version = wanted.version;
  // The smaller copies take a third as much again.
  held.bytes = picture ? picture->imageInfo().computeMinByteSize() / 3 * 4 : kNothingHeld;
  held.thumbnail =
      picture ? std::make_shared<const ui::Thumbnail>(ui::Thumbnail{std::move(picture)}) : nullptr;
  held.used = used_;
  bytes_ += held.bytes;
  while (bytes_ > kMostHeld) {
    auto oldest = held_.end();
    for (auto each = held_.begin(); each != held_.end(); ++each) {
      if (!wants(each->first) &&
          (oldest == held_.end() || each->second.used < oldest->second.used)) {
        oldest = each;
      }
    }
    if (oldest == held_.end()) {
      break;
    }
    bytes_ -= oldest->second.bytes;
    held_.erase(oldest);
  }
  if (options_.changed) {
    options_.changed();
  }
}

void Thumbnails::keep(std::map<uint64_t, std::string> volumes) {
  {
    std::lock_guard held(lock_);
    kept_ = std::move(volumes);
  }
  ready_ = true;
  next();
}

std::optional<ThumbnailStore::Key> Thumbnails::keyOf(const std::string &path) {
  struct stat about = {};
  if (::stat(path.c_str(), &about) != 0 || !S_ISREG(about.st_mode)) {
    return std::nullopt;
  }
  std::lock_guard held(lock_);
  auto volume = kept_.find(about.st_dev);
  if (volume == kept_.end()) {
    return std::nullopt;
  }
  return ThumbnailStore::Key{volume->second, about.st_ino, static_cast<uint64_t>(about.st_size),
                             static_cast<uint64_t>(std::max<time_t>(about.st_mtime, 0))};
}

void Thumbnails::forget(const std::string &path) {
  if (!ui::files::pictured(ui::files::leaf(path))) {
    return;
  }
  // A link's thumbnail is of the file it leads to, which stays.
  struct stat about = {};
  if (::lstat(path.c_str(), &about) != 0 || !S_ISREG(about.st_mode)) {
    return;
  }
  if (auto key = keyOf(path)) {
    queue([this, key = std::move(*key)] { store_.forget(key.volume, key.file); });
  }
}

void Thumbnails::queue(std::function<void()> work) {
  std::lock_guard held(lock_);
  if (stopping_) {
    return;
  }
  work_.push_back(std::move(work));
  if (!thread_.joinable()) {
    thread_ = std::thread([this] { run(); });
  }
  waiting_.notify_one();
}

void Thumbnails::run() {
  for (;;) {
    std::function<void()> work;
    {
      std::unique_lock held(lock_);
      waiting_.wait(held, [this] { return stopping_ || !work_.empty(); });
      if (work_.empty()) {
        return;
      }
      work = std::move(work_.front());
      work_.pop_front();
    }
    work();
  }
}

void Thumbnails::stop() {
  running_ = false;
  *alive_ = false;
  wanted_.clear();
  wantedPaths_.clear();
  for (auto &maker : makers_) {
    maker->previewer.stop();
  }
  {
    std::lock_guard held(lock_);
    stopping_ = true;
  }
  waiting_.notify_all();
  // What was made is kept first.
  if (thread_.joinable()) {
    thread_.join();
  }
}
} // namespace desktop::files
