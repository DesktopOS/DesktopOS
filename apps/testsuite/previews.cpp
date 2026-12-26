/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPixmap.h"
#include <algorithm>
#include <array>
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <chrono>
#include <client.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <drawing/raster.h>
#include <drawing/tone.h>
#include <functional>
#include <media.rpc.h>
#include <media/streams.h>
#include <memory>
#include <settings/registry.h>
#include <settings/store.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <ui/files/preview.h>
#include <unistd.h>
#include <vector>

#include <archive.h>

#include "../../services/compositor/window-service.h"
#include "pictures.h"
#include "recordings.h"

// Previews decoding pictures in Previewer, started restricted to the one file: each format the
// system decodes reaching the program at the size asked for, upright, an animation's frames in turn
// as each is due, text read with its line endings made newlines and a long one cut short, and what
// is neither, or not there, said so. See library/ui/files.md#previews.
namespace desktop::preview_test {
namespace {
using ui::files::Preview;
using Status = ui::files::Preview::Status;
using Kind = ui::files::Preview::Kind;
using ui::files::Previewer;

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Preview check failed: %s.", message);
      ++failures;
    }
    return okay;
  }
};

bool write(const std::string &path, const uint8_t *bytes, size_t size) {
  auto *file = std::fopen(path.c_str(), "wb");
  if (!file) {
    return false;
  }
  auto wrote = std::fwrite(bytes, 1, size, file);
  std::fclose(file);
  return wrote == size;
}

// A BMP of `width` by `height` pixels of one color, as 24-bit rows from the bottom up.
std::vector<uint8_t> bitmap(uint32_t width, uint32_t height, SkColor color) {
  auto row = (width * 3 + 3) / 4 * 4;
  auto pixels = row * height;
  std::vector<uint8_t> bytes(54 + pixels);
  auto put = [&bytes](size_t at, uint32_t value, int count) {
    for (int i = 0; i < count; ++i) {
      bytes[at + i] = static_cast<uint8_t>(value >> (8 * i));
    }
  };
  bytes[0] = 'B';
  bytes[1] = 'M';
  put(2, static_cast<uint32_t>(bytes.size()), 4);
  put(10, 54, 4);
  put(14, 40, 4);
  put(18, width, 4);
  put(22, height, 4);
  put(26, 1, 2);
  put(28, 24, 2);
  put(34, pixels, 4);
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      auto at = 54 + y * row + x * 3;
      bytes[at] = SkColorGetB(color);
      bytes[at + 1] = SkColorGetG(color);
      bytes[at + 2] = SkColorGetR(color);
    }
  }
  return bytes;
}

// The test JPEG with its one EXIF tag, a pointer to the EXIF directory, made the orientation
// "turned a quarter clockwise" instead: its left half, red, belongs at the top.
std::vector<uint8_t> turnedJpeg() {
  std::vector<uint8_t> bytes(std::begin(test_pictures::kJpeg), std::end(test_pictures::kJpeg));
  const uint8_t pointer[] = {0x87, 0x69, 0x00, 0x04, 0x00, 0x00,
                             0x00, 0x01, 0x00, 0x00, 0x00, 0x1a};
  const uint8_t orientation[] = {0x01, 0x12, 0x00, 0x03, 0x00, 0x00,
                                 0x00, 0x01, 0x00, 0x06, 0x00, 0x00};
  auto found = std::search(bytes.begin(), bytes.end(), std::begin(pointer), std::end(pointer));
  if (found == bytes.end()) {
    return {};
  }
  std::copy(std::begin(orientation), std::end(orientation), found);
  return bytes;
}

// A GIF `side` pixels square showing each of `colors` in turn, at most four, each for 50 ms, and
// repeating for ever when `loops` says so. Its LZW data clears the table before each pixel, so
// every code is three bits and no encoder is needed.
std::vector<uint8_t> gif(uint8_t side, const std::vector<SkColor> &colors, bool loops) {
  std::vector<uint8_t> bytes = {'G', 'I', 'F', '8', '9', 'a', side, 0, side, 0, 0xf1, 0, 0};
  for (size_t index = 0; index < 4; ++index) {
    auto color = index < colors.size() ? colors[index] : SK_ColorBLACK;
    bytes.insert(bytes.end(), {static_cast<uint8_t>(SkColorGetR(color)),
                               static_cast<uint8_t>(SkColorGetG(color)),
                               static_cast<uint8_t>(SkColorGetB(color))});
  }
  if (loops) {
    const uint8_t netscape[] = {0x21, 0xff, 0x0b, 'N', 'E', 'T', 'S', 'C', 'A', 'P',
                                'E',  '2',  '.',  '0', 3,   1,   0,   0,   0};
    bytes.insert(bytes.end(), std::begin(netscape), std::end(netscape));
  }
  for (size_t index = 0; index < colors.size(); ++index) {
    bytes.insert(bytes.end(), {0x21, 0xf9, 4, 0, 5, 0, 0, 0});
    bytes.insert(bytes.end(), {0x2c, 0, 0, 0, 0, side, 0, side, 0, 0, 2});
    std::vector<uint8_t> packed;
    uint32_t bits = 0, count = 0;
    auto emit = [&](uint32_t code) {
      bits |= code << count;
      count += 3;
      while (count >= 8) {
        packed.push_back(static_cast<uint8_t>(bits));
        bits >>= 8;
        count -= 8;
      }
    };
    for (int pixel = 0; pixel < side * side; ++pixel) {
      emit(4);
      emit(static_cast<uint32_t>(index));
    }
    emit(5);
    if (count) {
      packed.push_back(static_cast<uint8_t>(bits));
    }
    for (size_t at = 0; at < packed.size(); at += 255) {
      auto length = std::min<size_t>(255, packed.size() - at);
      bytes.push_back(static_cast<uint8_t>(length));
      bytes.insert(bytes.end(), packed.begin() + static_cast<ptrdiff_t>(at),
                   packed.begin() + static_cast<ptrdiff_t>(at + length));
    }
    bytes.push_back(0);
  }
  bytes.push_back(0x3b);
  return bytes;
}

// A PDF of the objects given, numbered from 1 in order, the first the catalog, with an information
// dictionary giving `title`, if it is not empty, and `trailer` added to its trailer.
std::string pdf(const std::vector<std::string> &objects, const std::string &title = {},
                const std::string &trailer = {}) {
  std::string out = "%PDF-1.4\n";
  std::vector<size_t> offsets;
  auto all = objects;
  if (!title.empty()) {
    all.push_back("<< /Title (" + title + ") >>");
  }
  for (size_t index = 0; index < all.size(); ++index) {
    offsets.push_back(out.size());
    out += std::to_string(index + 1) + " 0 obj\n" + all[index] + "\nendobj\n";
  }
  auto xref = out.size();
  out += "xref\n0 " + std::to_string(all.size() + 1) + "\n0000000000 65535 f \n";
  for (auto offset : offsets) {
    char line[32];
    std::snprintf(line, sizeof(line), "%010zu 00000 n \n", offset);
    out += line;
  }
  out += "trailer\n<< /Size " + std::to_string(all.size() + 1) + " /Root 1 0 R" +
         (title.empty() ? std::string() : " /Info " + std::to_string(all.size()) + " 0 R") +
         trailer + " >>\nstartxref\n" + std::to_string(xref) + "\n%%EOF\n";
  return out;
}

// A page 200 points by 100 drawing `content`, and its content stream, as objects `at` and `at + 1`.
std::vector<std::string> page(int at, const std::string &content,
                              const std::string &resources = {}) {
  return {"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Contents " +
              std::to_string(at + 1) + " 0 R" + resources + " >>",
          "<< /Length " + std::to_string(content.size()) + " >>\nstream\n" + content +
              "\nendstream"};
}

// An AVI of kAviPictures uncompressed I420 pictures of red, ten a second, and as long a silence of
// mono IMA ADPCM at 8 kHz, a block of 801 samples after each picture: what the suite's media
// extension reads and decodes (apps/testsuite/sdk/media.cpp), and the system does not. Picture
// `ending`, if it is one, begins with the sample that ends the extension.
constexpr uint32_t kAviWidth = 64, kAviHeight = 48, kAviPictures = 20;
constexpr const char *kMediaFixture = "/User/Apps/MediaFixture/MediaFixture";

std::vector<uint8_t> avi(uint32_t ending = kAviPictures) {
  using Bytes = std::vector<uint8_t>;
  auto u16 = [](Bytes &into, uint32_t value) {
    into.push_back(static_cast<uint8_t>(value));
    into.push_back(static_cast<uint8_t>(value >> 8));
  };
  auto u32 = [&u16](Bytes &into, uint32_t value) {
    u16(into, value & 0xffff);
    u16(into, value >> 16);
  };
  auto name = [](Bytes &into, const char *fourcc) { into.insert(into.end(), fourcc, fourcc + 4); };
  auto chunk = [&](Bytes &into, const char *fourcc, const Bytes &body) {
    name(into, fourcc);
    u32(into, static_cast<uint32_t>(body.size()));
    into.insert(into.end(), body.begin(), body.end());
    if (body.size() & 1) {
      into.push_back(0);
    }
  };
  auto list = [&](Bytes &into, const char *type, const Bytes &body) {
    Bytes listed;
    name(listed, type);
    listed.insert(listed.end(), body.begin(), body.end());
    chunk(into, "LIST", listed);
  };
  // Each stream's header: its kind and codec, a picture's time or a sample's in scale / rate, how
  // many, and a sample's size, with no frame rectangle.
  auto streamHeader = [&](const char *kind, const char *handler, uint32_t rate, uint32_t length,
                          uint32_t sampleSize) {
    Bytes header;
    name(header, kind);
    name(header, handler);
    // Flags, priority and language, initial frames, scale, rate, start, length, buffer size,
    // quality, sample size, and the frame rectangle.
    for (auto field : {0u, 0u, 0u, 1u, rate, 0u, length, 0u, 0u, sampleSize, 0u, 0u}) {
      u32(header, field);
    }
    return header;
  };

  Bytes header;
  Bytes main;
  for (auto field :
       {100000u, 0u, 0u, 0u, kAviPictures, 0u, 2u, 0u, kAviWidth, kAviHeight, 0u, 0u, 0u, 0u}) {
    u32(main, field);
  }
  chunk(header, "avih", main);

  Bytes video;
  chunk(video, "strh", streamHeader("vids", "I420", 10, kAviPictures, 0));
  Bytes bitmap;
  for (auto field : {40u, kAviWidth, kAviHeight}) {
    u32(bitmap, field);
  }
  u16(bitmap, 1);
  u16(bitmap, 12);
  name(bitmap, "I420");
  for (auto field : {kAviWidth * kAviHeight * 3 / 2, 0u, 0u, 0u, 0u}) {
    u32(bitmap, field);
  }
  chunk(video, "strf", bitmap);
  list(header, "strl", video);

  // A block of 404 bytes is its first sample, then 800 more at four bits each.
  constexpr uint32_t kRate = 8000, kBlock = 404, kBlockSamples = 801;
  constexpr uint32_t kBytesASecond = (kBlock * kRate + kBlockSamples / 2) / kBlockSamples;
  Bytes sound;
  chunk(sound, "strh", streamHeader("auds", "\0\0\0\0", kBytesASecond, kAviPictures, kBlock));
  Bytes wave;
  u16(wave, 0x11);
  u16(wave, 1);
  u32(wave, kRate);
  u32(wave, kBytesASecond);
  u16(wave, kBlock);
  u16(wave, 4);
  u16(wave, 2);
  u16(wave, kBlockSamples);
  chunk(sound, "strf", wave);
  list(header, "strl", sound);

  Bytes movie;
  for (uint32_t index = 0; index < kAviPictures; ++index) {
    Bytes picture(kAviWidth * kAviHeight, 81);
    picture.resize(kAviWidth * kAviHeight * 5 / 4, 90);
    picture.resize(kAviWidth * kAviHeight * 3 / 2, 240);
    if (index == ending) {
      picture[0] = 0xee;
    }
    chunk(movie, "00dc", picture);
    chunk(movie, "01wb", Bytes(kBlock, 0));
  }

  Bytes body;
  name(body, "AVI ");
  list(body, "hdrl", header);
  list(body, "movi", movie);
  Bytes file;
  chunk(file, "RIFF", body);
  return file;
}

bool near(SkColor got, SkColor wanted) {
  return std::abs(int(SkColorGetR(got)) - int(SkColorGetR(wanted))) <= 32 &&
         std::abs(int(SkColorGetG(got)) - int(SkColorGetG(wanted))) <= 32 &&
         std::abs(int(SkColorGetB(got)) - int(SkColorGetB(wanted))) <= 32;
}

// The color at a fraction of the way across and down the preview's pixels.
SkColor colorAt(const Preview &preview, float across, float down) {
  SkPixmap pixels;
  if (!preview.image || !preview.image->peekPixels(&pixels)) {
    return SK_ColorTRANSPARENT;
  }
  return pixels.getColor(static_cast<int>(across * static_cast<float>(pixels.width() - 1)),
                         static_cast<int>(down * static_cast<float>(pixels.height() - 1)));
}

// How many of the preview's pixels are drawn on rather than left as the white page: a channel of
// them darker than half.
int inked(const Preview &preview) {
  SkPixmap pixels;
  if (!preview.image || !preview.image->peekPixels(&pixels)) {
    return 0;
  }
  int count = 0;
  for (int y = 0; y < pixels.height(); ++y) {
    for (int x = 0; x < pixels.width(); ++x) {
      auto color = pixels.getColor(x, y);
      count += SkColorGetR(color) < 128 || SkColorGetG(color) < 128 || SkColorGetB(color) < 128;
    }
  }
  return count;
}

bool sized(const Preview &preview, int width, int height) {
  return preview.image && preview.image->width() == width && preview.image->height() == height;
}

// A surface embedded in a window, served as the compositor serves one, in a 64 by 64 scene that
// shows it at (16, 16), 32 by 32, beneath the window's translucent buffer, black but for the hole
// it shows through: what a film is shown on, through `channel`. Counts the commits it composes.
struct Surface {
  explicit Surface(base::Executor &executor) {
    for (uint32_t y = 16; y < 48; ++y) {
      std::fill_n(window.begin() + y * 64 + 16, 32, 0u);
    }
    scene.attach({64, 64, 120});
    scene.place(1, {0, 0, 64, 64}, {0, 0, 64, 64});
    scene.show(1, compositor::Buffer(drawing::borrowRaster({window.data(), 64, 64, 64 * 4, true}),
                                     120, {}, true));
    service = std::make_unique<compositor::WindowService>(
        executor, scene, buffers,
        [this] {
          (void)scene.composite(*canvas->getCanvas());
          ++pass;
          ++commits;
          service->carry(0, pass);
          service->presented(0, pass, 0);
        },
        2, std::string());
    service->serveEmbedded();
    service->reconfigure(32, 32, 120);
    scene.embed(1, 2, {16, 16, 32, 32});
    auto pair = base::Channel::create();
    channel = std::move(pair.second);
    server = std::make_unique<rpc::Window::Server>(executor, std::move(pair.first), *service);
    server->start();
  }
  ~Surface() { server->stop(); }
  Surface(const Surface &) = delete;
  Surface &operator=(const Surface &) = delete;

  SkColor at(uint32_t x, uint32_t y) const { return SkColor(screen[y * 64 + x]); }

  std::vector<uint32_t> screen = std::vector<uint32_t>(64 * 64);
  sk_sp<SkSurface> canvas =
      drawing::wrapRaster({screen.data(), 64, 64, 64 * 4}, SkColorSpace::MakeSRGB());
  std::vector<uint32_t> window = std::vector<uint32_t>(64 * 64, 0xff000000);
  compositor::Scene scene;
  compositor::RasterBuffers buffers;
  std::unique_ptr<compositor::WindowService> service;
  std::unique_ptr<rpc::Window::Server> server;
  base::Channel channel;
  unsigned commits = 0;
  uint64_t pass = 0;
};

// Waits until `done`, or ten seconds have passed; whether it is done.
base::Async<bool> until(base::Executor &executor, std::function<bool()> done) {
  for (int waited = 0; waited < 200 && !done(); ++waited) {
    auto timer = base::Timer::create();
    timer.set(base::deadlineAfter(std::chrono::milliseconds(50)));
    (void)co_await base::Awaitable(executor, timer.handle());
  }
  co_return done();
}

// A decode started and then left to be overtaken by another, as a selection moving on does.
struct Overtaken {
  Preview preview;
  bool started = false, done = false;
};

base::Task overtaken(ui::files::Previewer &previewer, std::string path,
                     std::shared_ptr<Overtaken> into) {
  into->started = true;
  into->preview = co_await previewer.decode(std::move(path), 64, 64);
  into->done = true;
}

// Turns the suite's media extension on or off in system.media, which the Media service follows.
bool turnExtension(bool on) {
  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.media", error);
  if (!store) {
    return false;
  }
  if (on) {
    return store->reset("disabled", error) && store->save(error);
  }
  settings::Value::Array disabled{settings::Value(kMediaFixture)};
  return store->set("disabled", settings::Value(std::move(disabled)), error) && store->save(error);
}

// Whether system.media has the suite's media extension off, as a run stopped between turning it off
// and on again leaves the volume.
bool extensionIsOff() {
  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.media", error);
  const auto *off = store ? store->get("disabled") : nullptr;
  return off && off->isArray() &&
         std::ranges::any_of(off->asArray(), [](const settings::Value &each) {
           return each.isString() && each.asString() == kMediaFixture;
         });
}

// The suite's media extension decodes sound through the protocol, as Previewer has it do: the Media
// service gives the extension that decodes IMA ADPCM, which turns a block whose first sample is
// 1000 and whose steps are all naught into 801 samples of 1000. `turnedOn` is whether the extension
// was turned on just now, which the service may take a moment to follow.
void extensionSound(Checks &checks, bool turnedOn) {
  auto opened = base::openService("media");
  if (!checks.check(opened.ok(), "the Media service is reached")) {
    return;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::MediaExtensions::kInterfaceId);
  rpc::MediaExtensions::Client service(transport);
  auto ask = [&service] {
    auto request = service.decoderRequest();
    request.setCodec("adpcm-ima");
    return request.send().wait();
  };
  auto answered = ask();
  auto channel = answered.ok() ? answered.handles.extension.take() : base::Channel();
  for (int tries = 0; turnedOn && tries < 40 && !channel.valid(); ++tries) {
    usleep(100'000);
    answered = ask();
    channel = answered.ok() ? answered.handles.extension.take() : base::Channel();
  }
  if (!checks.check(answered.ok() &&
                        std::string_view(answered.results().getProgram().cStr()) == kMediaFixture &&
                        channel.valid(),
                    "the Media service starts the extension that decodes a codec")) {
    return;
  }
  auto connection = std::make_shared<media::extension::Connection>(std::move(channel));
  media::Track track;
  track.codec = media::Codec::kAdpcmIma;
  track.channels = 1;
  track.rate = 8000;
  track.blockAlign = 404;
  auto decoder = connection->openAudio(track);
  if (!checks.check(decoder && decoder->rate == 8000 && decoder->channels == 1,
                    "an extension's sound decoder opens")) {
    return;
  }
  media::Packet packet;
  packet.data.assign(404, 0);
  packet.data[0] = 1000 & 0xff;
  packet.data[1] = 1000 >> 8;
  std::vector<int16_t> samples;
  checks.check(decoder->decode(packet, samples) && samples.size() == 801 &&
                   std::all_of(samples.begin(), samples.end(),
                               [](int16_t sample) { return sample == 1000; }),
               "an extension decodes sound through the protocol");
}

base::Task run(base::Executor &executor, ui::files::Previewer &previewer, Checks &checks,
               std::string folder, std::string media) {
  struct Stop {
    base::Executor &executor;
    ~Stop() { executor.stop(); }
  } stop{executor};
  auto png = folder + "/halves.png";
  auto jpeg = folder + "/halves.jpg";
  auto turned = folder + "/turned.jpg";
  auto bmp = folder + "/green.bmp";
  auto text = folder + "/notes.txt";
  auto binary = folder + "/binary.dat";
  auto log = folder + "/long.log";
  auto looping = folder + "/looping.gif";
  auto once = folder + "/once.gif";
  auto shapes = folder + "/shapes.pdf";
  auto words = folder + "/words.pdf";
  auto locked = folder + "/locked.pdf";
  constexpr auto kAvif = "/User/Apps/ImageFixture/colors-animated-8bpc.avif";

  auto preview = co_await previewer.decode(png, 256, 256);
  checks.check(preview.status == Status::Decoded && preview.format == "PNG",
               "a PNG decodes and is named");
  checks.check(preview.width == 64 && preview.height == 32 && sized(preview, 64, 32),
               "at its own size when that fits");
  checks.check(near(colorAt(preview, 0.1f, 0.5f), SK_ColorRED) &&
                   near(colorAt(preview, 0.9f, 0.5f), SK_ColorBLUE),
               "with its pixels as they are");

  // sRGB's red is (234, 51, 35) in Display P3, as a window drawing in it would be given it.
  preview = co_await previewer.decode(png, 256, 256, 1, false, 0, display::color::kDisplayP3);
  auto wideRed = colorAt(preview, 0.1f, 0.5f);
  checks.check(preview.status == Status::Decoded && preview.image && preview.image->colorSpace() &&
                   !preview.image->colorSpace()->isSRGB() && SkColorGetR(wideRed) < 0xf8 &&
                   SkColorGetG(wideRed) > 0x20 && SkColorGetG(wideRed) < 0x50,
               "a picture is given in the space asked for, converted from sRGB");

  preview = co_await previewer.decode(png, 16, 16);
  checks.check(preview.width == 64 && sized(preview, 16, 8),
               "a picture larger than asked for is made smaller, keeping its proportions");
  checks.check(near(colorAt(preview, 0.1f, 0.5f), SK_ColorRED) &&
                   near(colorAt(preview, 0.9f, 0.5f), SK_ColorBLUE),
               "and still shows the picture");

  preview = co_await previewer.decode(jpeg, 32, 32);
  checks.check(preview.status == Status::Decoded && preview.format == "JPEG" &&
                   sized(preview, 32, 16),
               "a JPEG decodes reduced");
  checks.check(near(colorAt(preview, 0.1f, 0.5f), SK_ColorRED) &&
                   near(colorAt(preview, 0.9f, 0.5f), SK_ColorBLUE),
               "and shows the picture");

  preview = co_await previewer.decode(turned, 256, 256);
  checks.check(preview.width == 32 && preview.height == 64 && sized(preview, 32, 64),
               "a JPEG its EXIF orientation turns is given upright");
  checks.check(near(colorAt(preview, 0.5f, 0.1f), SK_ColorRED) &&
                   near(colorAt(preview, 0.5f, 0.9f), SK_ColorBLUE),
               "with its left half at the top");

  preview = co_await previewer.decode(bmp, 256, 256);
  checks.check(preview.status == Status::Decoded && preview.format == "BMP" &&
                   sized(preview, 40, 20) && near(colorAt(preview, 0.5f, 0.5f), SK_ColorGREEN),
               "a BMP decodes");

  preview = co_await previewer.decode(kAvif, 64, 64);
  checks.check(preview.status == Status::Decoded && preview.format == "AVIF" &&
                   preview.kind == Kind::Animation && preview.width == 150 &&
                   preview.height == 150 && sized(preview, 64, 64),
               "an AVIF decodes, its first frame made smaller");

  // An animation gives its first frame, then the rest as each is due, from the first again while it
  // repeats.
  preview = co_await previewer.decode(looping, 256, 256);
  checks.check(preview.status == Status::Decoded && preview.format == "GIF" &&
                   preview.kind == Kind::Animation && sized(preview, 8, 8) &&
                   near(colorAt(preview, 0.5f, 0.5f), SK_ColorRED),
               "an animated GIF gives its first frame");
  auto began = std::chrono::steady_clock::now();
  std::vector<SkColor> shown;
  for (int frames = 0; frames < 3; ++frames) {
    auto frame = co_await previewer.nextFrame();
    Preview holding;
    holding.image = frame;
    shown.push_back(frame ? colorAt(holding, 0.5f, 0.5f) : SK_ColorTRANSPARENT);
  }
  auto took = std::chrono::steady_clock::now() - began;
  checks.check(shown.size() == 3 && near(shown[0], SK_ColorBLUE) && near(shown[1], SK_ColorRED) &&
                   near(shown[2], SK_ColorBLUE),
               "and its next frames in turn, from the first again after the last");
  checks.check(took >= std::chrono::milliseconds(120),
               "each when the one before it has shown for its duration");

  preview = co_await previewer.decode(once, 16, 16);
  auto second = co_await previewer.nextFrame();
  auto third = co_await previewer.nextFrame();
  Preview secondShown;
  secondShown.image = second;
  checks.check(preview.kind == Kind::Animation && sized(preview, 8, 8) && second &&
                   second->width() == 8 && near(colorAt(secondShown, 0.5f, 0.5f), SK_ColorBLUE) &&
                   !third,
               "an animation that does not repeat ends after its last frame");

  preview = co_await previewer.decode(png, 64, 64);
  checks.check(preview.kind == Kind::Picture && !(co_await previewer.nextFrame()),
               "a picture has no frames after the first");

  // A font is shown as a specimen, drawn at the scale asked for, and named by its family and style.
  preview = co_await previewer.decode("/Desktop/Fonts/Cousine-Regular.ttf", 2048, 2048, 2);
  checks.check(preview.status == Status::Decoded && preview.kind == Kind::Font &&
                   preview.format == "TrueType font" && preview.title == "Cousine Regular",
               "a font is named by its family and style");
  checks.check(preview.image && preview.image->width() == 1280 &&
                   near(colorAt(preview, 0, 0), SK_ColorWHITE) && inked(preview) > 1000,
               "and shows a specimen of it, at the scale asked for");
  preview = co_await previewer.decode("/Desktop/Fonts/Cousine-Regular.ttf", 1000, 10000, 1, true);
  checks.check(preview.scalable && preview.image && preview.image->width() == 1000,
               "or filling the size asked for, as a window a person resized asks");
  preview = co_await previewer.decode("/Desktop/Fonts/NotoSansArabic.ttf", 2048, 2048, 1);
  checks.check(preview.kind == Kind::Font && preview.image && preview.image->width() == 640 &&
                   inked(preview) > 500,
               "a font without Latin letters shows a script it has");
  preview = co_await previewer.decode("/Desktop/Fonts/Noto-COLRv1.ttf", 2048, 2048, 1);
  checks.check(preview.kind == Kind::Font && preview.image && inked(preview) > 0,
               "and one with neither, the first of its characters");

  // A PDF shows its first page, a point to 4/3 of a unit, and draws any other asked for.
  preview = co_await previewer.decode(shapes, 2048, 2048, 1);
  if (!checks.check(preview.status == Status::Decoded && preview.kind == Kind::Document &&
                        preview.format == "PDF" && preview.pages == 2 && preview.title == "Shapes",
                    "a PDF is a document of its pages, with its title")) {
    base::logError("PDF: status %d, kind %d, format '%s', %u pages, title '%s', %dx%d.",
                   static_cast<int>(preview.status), static_cast<int>(preview.kind),
                   preview.format.c_str(), preview.pages, preview.title.c_str(),
                   preview.image ? preview.image->width() : 0,
                   preview.image ? preview.image->height() : 0);
  }
  checks.check(sized(preview, 267, 133) && near(colorAt(preview, 0.5f, 0.5f), SK_ColorRED) &&
                   near(colorAt(preview, 0.02f, 0.02f), SK_ColorWHITE),
               "its first page is drawn on white, a point to 4/3 of a unit");
  auto pageTwo = co_await previewer.page(1);
  Preview secondPage;
  secondPage.image = pageTwo;
  checks.check(pageTwo && near(colorAt(secondPage, 0.5f, 0.5f), SK_ColorBLUE),
               "and another page when asked for it");
  checks.check(!(co_await previewer.page(2)), "but not a page it does not have");
  preview = co_await previewer.decode(shapes, 600, 600, 1, true, 1);
  checks.check(preview.status == Status::Decoded && preview.scalable && preview.page == 1 &&
                   sized(preview, 600, 300) && near(colorAt(preview, 0.5f, 0.5f), SK_ColorBLUE),
               "a page asked for first is drawn first, filling the size asked for");
  preview = co_await previewer.decode(shapes, 600, 600, 1, false, 7);
  checks.check(preview.page == 1 && near(colorAt(preview, 0.5f, 0.5f), SK_ColorBLUE),
               "and one it does not have, its last");
  preview = co_await previewer.decode(words, 2048, 2048, 2);
  checks.check(preview.status == Status::Decoded && sized(preview, 533, 267) &&
                   inked(preview) > 100,
               "text in a font it does not embed is drawn, at the scale asked for");
  preview = co_await previewer.decode(locked, 2048, 2048, 1);
  checks.check(preview.status == Status::Locked && preview.kind == Kind::Document,
               "one that needs a password says so");

  // An SVG is drawn at its own size at the scale asked for, or its view box's without one.
  preview = co_await previewer.decode(folder + "/halves.svg", 2048, 2048, 2);
  checks.check(preview.status == Status::Decoded && preview.format == "SVG" &&
                   preview.kind == Kind::Picture && preview.width == 60 && preview.height == 30 &&
                   sized(preview, 120, 60) && near(colorAt(preview, 0.1f, 0.5f), SK_ColorRED) &&
                   near(colorAt(preview, 0.9f, 0.5f), SK_ColorBLUE),
               "an SVG is drawn at its own size, at the scale asked for");
  preview = co_await previewer.decode(folder + "/boxed.svg", 2048, 2048, 1);
  checks.check(preview.format == "SVG" && sized(preview, 40, 20) &&
                   near(colorAt(preview, 0.5f, 0.5f), SK_ColorGREEN),
               "one giving only a view box at the view box's");
  preview = co_await previewer.decode(folder + "/words.svg", 2048, 2048, 1);
  checks.check(preview.format == "SVG" && inked(preview) > 50, "and its text is drawn");
  preview = co_await previewer.decode(folder + "/halves.svg", 300, 300, 1, true);
  checks.check(preview.scalable && sized(preview, 300, 150) &&
                   near(colorAt(preview, 0.9f, 0.5f), SK_ColorBLUE),
               "an SVG asked to fill is drawn as large as fits");
  preview = co_await previewer.decode(folder + "/page.xml", 2048, 2048, 1);
  checks.check(preview.status == Status::Decoded && preview.kind == Kind::Text,
               "XML that is not SVG is text");

  // A recording is named by its tags, with the picture it carries, and plays when asked, on the
  // audio output the machine has, if it has one. The machine the suite runs on usually has none.
  struct Recorded {
    const char *name;
    const char *format;
    const char *title;
    uint64_t length;
    bool cover;
  };
  for (auto recorded : {Recorded{"tone.wav", "WAV", "A tone", 500, false},
                        Recorded{"tone.aiff", "AIFF", "", 500, false},
                        Recorded{"tone.flac", "FLAC", "Flac tone", 500, true},
                        Recorded{"silence.mp3", "MP3", "Silence", 522, true},
                        Recorded{"tone.ogg", "Ogg Vorbis", "Vorbis tone", 500, false},
                        Recorded{"tone.opus", "Opus", "Opus tone", 500, false}}) {
    preview = co_await previewer.decode(folder + "/" + recorded.name, 2048, 2048, 1);
    auto lengthOkay =
        preview.length + 30 >= recorded.length && preview.length <= recorded.length + 30;
    if (!checks.check(preview.status == Status::Decoded && preview.kind == Kind::Sound &&
                          preview.format == recorded.format && preview.title == recorded.title &&
                          lengthOkay && bool(preview.image) == recorded.cover &&
                          (!recorded.cover || sized(preview, 64, 32)),
                      "a recording is named, with its format, length and cover")) {
      base::logError(
          "%s: status %d, kind %d, format '%s', title '%s', %llu ms, cover %dx%d.", recorded.name,
          static_cast<int>(preview.status), static_cast<int>(preview.kind), preview.format.c_str(),
          preview.title.c_str(), static_cast<unsigned long long>(preview.length),
          preview.image ? preview.image->width() : 0, preview.image ? preview.image->height() : 0);
    }
    auto before = co_await previewer.playback(0);
    if (!checks.check(before && before->playback.position == 0 && !before->playback.playing,
                      "a recording shown waits at its start")) {
      continue;
    }
    if (co_await previewer.play()) {
      // Played on an output: it moves on, and stops at its end.
      auto since = before->generation;
      auto reached = Previewer::Played();
      for (int changes = 0; changes < 20 && !reached.playback.ended; ++changes) {
        auto played = co_await previewer.playback(since);
        if (!played) {
          break;
        }
        since = played->generation;
        reached = *played;
      }
      checks.check(reached.playback.ended && !reached.playback.playing &&
                       reached.playback.position + 30 >= recorded.length,
                   "a recording plays to its end");
    }
    (void)co_await previewer.seek(250);
    auto sought = co_await previewer.playback(before->generation);
    checks.check(sought && sought->playback.position >= 240 && sought->playback.position <= 260,
                 "and goes where it is asked to");
  }

  // A recording kept in a container the media engine reads plays as any other does, FLAC and PCM
  // with the engine's own decoders too, rather than an extension's.
  struct Contained {
    const char *name;
    const char *format;
    uint64_t length;
    uint64_t seek = 1000;
  };
  for (auto contained :
       {Contained{"bear-audio-lc-aac.aac", "AAC", 2794},
        Contained{"bear-640x360-a_frag.mp4", "AAC", 2803},
        Contained{"bear-opus.webm", "Opus", 2741}, Contained{"bear-vorbis.webm", "Vorbis", 2744},
        Contained{"sfx-flac.mp4", "FLAC", 289, 150},
        Contained{"bear_pcm_s16be.mov", "PCM", 1069}}) {
    preview = co_await previewer.decode(media + "/" + contained.name, 2048, 2048, 1);
    auto lengthOkay =
        preview.length + 30 >= contained.length && preview.length <= contained.length + 30;
    if (!checks.check(preview.status == Status::Decoded && preview.kind == Kind::Sound &&
                          preview.format == contained.format && lengthOkay,
                      "a contained recording is shown with its format and length")) {
      base::logError("%s: status %d, kind %d, format '%s', %llu ms.", contained.name,
                     static_cast<int>(preview.status), static_cast<int>(preview.kind),
                     preview.format.c_str(), static_cast<unsigned long long>(preview.length));
      continue;
    }
    auto before = co_await previewer.playback(0);
    (void)co_await previewer.seek(contained.seek);
    auto sought = before ? co_await previewer.playback(before->generation) : std::nullopt;
    checks.check(sought && sought->playback.position + 10 >= contained.seek &&
                     sought->playback.position <= contained.seek + 10,
                 "a contained recording goes where it is asked to");
  }

  // A film shows its first picture, upright, named by its container and codecs, and plays: its
  // pictures come as each is due, silently where there is no sound output, a seek shows the picture
  // it goes to at once, and it stops at its end.
  struct Filmed {
    const char *name;
    const char *format;
    int width, height;
    uint64_t length;
  };
  for (auto filmed : {Filmed{"bear.mp4", "MP4, H.264, AAC", 320, 180, 1069},
                      Filmed{"bear-av1-opus.mp4", "MP4, AV1, Opus", 320, 240, 2741},
                      Filmed{"bear-320x240-v_frag-hevc.mp4", "MP4, HEVC", 320, 240, 2737},
                      Filmed{"bear-320x240-v_frag-vp9.mp4", "MP4, VP9", 320, 240, 2736},
                      Filmed{"bear.webm", "WebM, VP8, Vorbis", 320, 180, 1001},
                      Filmed{"bear-av1.webm", "WebM, AV1", 320, 240, 2702},
                      Filmed{"testsrc.mkv", "Matroska, H.264", 320, 240, 900},
                      Filmed{"bear_rotate_90.mp4", "QuickTime, H.264", 720, 1280, 3000}}) {
    preview = co_await previewer.decode(media + "/" + filmed.name, 2048, 2048, 1);
    auto lengthOkay = preview.length + 50 >= filmed.length && preview.length <= filmed.length + 50;
    if (!checks.check(preview.status == Status::Decoded && preview.kind == Kind::Video &&
                          preview.format == filmed.format && lengthOkay &&
                          int(preview.width) == filmed.width &&
                          int(preview.height) == filmed.height &&
                          sized(preview, filmed.width, filmed.height),
                      "a film is shown with its first picture, format, size and length")) {
      base::logError(
          "%s: status %d, kind %d, format '%s', %ux%u, %llu ms, picture %dx%d.", filmed.name,
          static_cast<int>(preview.status), static_cast<int>(preview.kind), preview.format.c_str(),
          preview.width, preview.height, static_cast<unsigned long long>(preview.length),
          preview.image ? preview.image->width() : 0, preview.image ? preview.image->height() : 0);
      continue;
    }
    // The bear is a picture of many colors, not one.
    checks.check(!near(colorAt(preview, 0.2f, 0.2f), colorAt(preview, 0.5f, 0.5f)) ||
                     !near(colorAt(preview, 0.8f, 0.8f), colorAt(preview, 0.5f, 0.5f)),
                 "a film's first picture is drawn");
    auto before = co_await previewer.playback(0);
    if (!checks.check(before && !before->playback.playing && before->playback.position == 0,
                      "a film shown waits at its start")) {
      continue;
    }
    // Its pictures are shown only on a surface embedded in the window showing it.
    Surface surface(executor);
    checks.check(co_await previewer.present(std::move(surface.channel)) &&
                     co_await previewer.play(),
                 "a film plays on a surface, with or without sound");
    // Five, fewer than the shortest clip, the Matroska one, has after its first.
    checks.check(co_await until(executor, [&surface] { return surface.commits >= 5; }),
                 "a playing film's pictures are committed to its surface");
    auto since = before->generation;
    auto reached = Previewer::Played();
    for (int changes = 0; changes < 40 && !reached.playback.ended; ++changes) {
      auto played = co_await previewer.playback(since);
      if (!played) {
        break;
      }
      since = played->generation;
      reached = *played;
    }
    checks.check(reached.playback.ended && !reached.playback.playing &&
                     reached.playback.position + 100 >= filmed.length,
                 "a film plays to its end");
    checks.check(reached.playback.showing, "its playback says its pictures show on its surface");
    auto committed = surface.commits;
    (void)co_await previewer.seek(filmed.length / 2);
    auto shown =
        co_await until(executor, [&surface, committed] { return surface.commits > committed; });
    auto sought = co_await previewer.playback(since);
    checks.check(shown && sought && !sought->playback.playing &&
                     sought->playback.position + 10 >= filmed.length / 2 &&
                     sought->playback.position <= filmed.length / 2 + 10,
                 "a paused film shows the picture a seek goes to");
  }

  // Ten bits a sample are drawn as eight: a picture encoded in ten bits looks as the same picture
  // encoded in eight does, everywhere across it.
  auto eight = co_await previewer.decode(media + "/hevc-8bit.mp4", 2048, 2048, 1);
  preview = co_await previewer.decode(media + "/hevc-10bit.mp4", 2048, 2048, 1);
  auto alike = true;
  for (int y = 1; y < 8 && alike; ++y) {
    for (int x = 1; x < 8 && alike; ++x) {
      alike = near(colorAt(preview, x / 8.0f, y / 8.0f), colorAt(eight, x / 8.0f, y / 8.0f));
    }
  }
  if (!checks.check(eight.status == Status::Decoded && preview.status == Status::Decoded &&
                        preview.kind == Kind::Video && preview.format == "MP4, HEVC" &&
                        sized(preview, 1280, 720) && sized(eight, 1280, 720) && alike,
                    "a film of ten bits a sample is drawn as one of eight")) {
    base::logError("hevc-10bit.mp4: status %d and %d, picture %dx%d, %08x and %08x.",
                   static_cast<int>(eight.status), static_cast<int>(preview.status),
                   preview.image ? preview.image->width() : 0,
                   preview.image ? preview.image->height() : 0, colorAt(eight, 0.5f, 0.5f),
                   colorAt(preview, 0.5f, 0.5f));
  }

  // Each codec's picture of four blocks, yellow, red, blue and green from the top left, is drawn in
  // those colors: each block's own channels bright and the others dark. Not exactly them: the HEVC
  // and AV1 clips' samples were made with BT.601's matrix and are labeled BT.709's, which a player
  // honors, so their green is (0, 216, 0).
  auto shows = [](SkColor color, bool red, bool green, bool blue) {
    auto channel = [](unsigned value, bool lit) { return lit ? value >= 176 : value < 64; };
    return channel(SkColorGetR(color), red) && channel(SkColorGetG(color), green) &&
           channel(SkColorGetB(color), blue);
  };
  for (auto name :
       {"four-colors.mp4", "four-colors-hevc.mp4", "four-colors-av1.mp4", "four-colors-vp9.webm"}) {
    preview = co_await previewer.decode(media + "/" + name, 2048, 2048, 1);
    auto yellow = colorAt(preview, 0.25f, 0.25f), red = colorAt(preview, 0.75f, 0.25f);
    auto blue = colorAt(preview, 0.25f, 0.75f), green = colorAt(preview, 0.75f, 0.75f);
    if (!checks.check(preview.status == Status::Decoded && preview.kind == Kind::Video &&
                          shows(yellow, true, true, false) && shows(red, true, false, false) &&
                          shows(blue, false, false, true) && shows(green, false, true, false),
                      "a film's colors are drawn as they were encoded")) {
      base::logError("%s: status %d, colors %08x %08x %08x %08x.", name,
                     static_cast<int>(preview.status), yellow, red, blue, green);
    }
  }

  // The same four colors in a row, each 80 by 8, under noise in ten bits a sample. A 10-bit stream
  // may step from a busy block to a flat one's quantizer by more than an 8-bit one may, and this
  // does, so a decoder that refuses the step leaves the colors gray (ports/libhevc/README.md).
  {
    preview = co_await previewer.decode(media + "/hevc-fine-blocks.mp4", 2048, 2048, 1);
    auto yellow = colorAt(preview, 0.125f, 0.98f), red = colorAt(preview, 0.375f, 0.98f);
    auto blue = colorAt(preview, 0.625f, 0.98f), green = colorAt(preview, 0.875f, 0.98f);
    if (!checks.check(preview.status == Status::Decoded && sized(preview, 320, 200) &&
                          shows(yellow, true, true, false) && shows(red, true, false, false) &&
                          shows(blue, false, false, true) && shows(green, false, true, false),
                      "a flat block after a busy one is decoded in ten bits a sample")) {
      base::logError("hevc-fine-blocks.mp4: status %d, colors %08x %08x %08x %08x.",
                     static_cast<int>(preview.status), yellow, red, blue, green);
    }
  }

  // A film's pictures are drawn on its surface, filling it, and nowhere else.
  {
    preview = co_await previewer.decode(media + "/four-colors.mp4", 2048, 2048, 1);
    Surface surface(executor);
    auto presenting = co_await previewer.present(std::move(surface.channel));
    checks.check(presenting && co_await previewer.play(), "a film is shown on an embedded surface");
    (void)co_await until(executor, [&] { return !presenting || surface.commits >= 2; });
    auto yellow = surface.at(24, 24), red = surface.at(40, 24);
    auto blue = surface.at(24, 40), green = surface.at(40, 40);
    if (!checks.check(surface.commits >= 2 && shows(yellow, true, true, false) &&
                          shows(red, true, false, false) && shows(blue, false, false, true) &&
                          shows(green, false, true, false) && surface.at(8, 8) == 0xff000000,
                      "a playing film's pictures fill its surface")) {
      base::logError("four-colors.mp4 on a surface: %u commits, colors %08x %08x %08x %08x.",
                     surface.commits, yellow, red, blue, green);
    }
    (void)co_await previewer.pause();
  }

  // A film in PQ is shown as its container says it is: its first picture, and what is committed to
  // its surface, are the same film's that says nothing, taken as PQ's and BT.2020's and tone
  // mapped.
  {
    constexpr const char *kPlain = "bear-320x240-v_frag-vp9.mp4";
    std::vector<uint8_t> bytes;
    if (auto *file = std::fopen((media + "/" + kPlain).c_str(), "rb")) {
      std::array<uint8_t, 4096> part;
      while (auto got = std::fread(part.data(), 1, part.size(), file)) {
        bytes.insert(bytes.end(), part.begin(), part.begin() + static_cast<ptrdiff_t>(got));
      }
      std::fclose(file);
    }
    // Its VP9 configuration's primaries and transfer function, which are unspecified, after its
    // type, version and flags, profile, level, and depth and range.
    constexpr std::string_view kConfiguration = "vpcC";
    auto at = std::ranges::search(bytes, kConfiguration).begin();
    auto named = bytes.end() - at > 13 && at[11] == 2 && at[12] == 2;
    if (named) {
      at[11] = 9;
      at[12] = 16;
    }
    auto path = folder + "/pq.mp4";
    checks.check(named && write(path, bytes.data(), bytes.size()), "a film in PQ is written");

    auto space = SkColorSpace::MakeRGB(drawing::pqCurve(), SkNamedGamut::kRec2020);
    auto filter = drawing::toneMap(drawing::kUsualPeak / drawing::kReferenceWhite);
    auto converted = [&](SkColor color) {
      uint32_t from = color, into = 0;
      auto canvas = drawing::wrapRaster({&into, 1, 1, 4}, SkColorSpace::MakeSRGB());
      SkPaint paint;
      paint.setColorFilter(filter);
      canvas->getCanvas()->drawImage(
          drawing::reinterpretInPlace(drawing::borrowRaster({&from, 1, 1, 4}), space), 0, 0,
          SkSamplingOptions(), &paint);
      return SkColor(into);
    };
    // Paused at its start, where a seek has it commit its first picture.
    auto shown = [&](Surface &surface) -> base::Async<bool> {
      co_return co_await previewer.present(std::move(surface.channel)) &&
          co_await previewer.seek(0) &&
          co_await until(executor, [&surface] { return surface.commits >= 1; });
    };
    auto plain = co_await previewer.decode(media + "/" + kPlain, 2048, 2048, 1);
    Surface plainly(executor);
    auto bothShown = co_await shown(plainly);
    preview = co_await previewer.decode(path, 2048, 2048, 1);
    Surface surface(executor);
    bothShown = co_await shown(surface) && bothShown;
    auto alike = true, changed = false, alikeOn = true, changedOn = false;
    for (int y = 1; y < 8; ++y) {
      for (int x = 1; x < 8; ++x) {
        auto before = colorAt(plain, x / 8.0f, y / 8.0f),
             now = colorAt(preview, x / 8.0f, y / 8.0f);
        alike = alike && near(now, converted(before));
        changed = changed || !near(now, before);
        auto across = static_cast<uint32_t>(16 + 4 * x), down = static_cast<uint32_t>(16 + 4 * y);
        before = plainly.at(across, down);
        now = surface.at(across, down);
        alikeOn = alikeOn && near(now, converted(before));
        changedOn = changedOn || !near(now, before);
      }
    }
    if (!checks.check(plain.status == Status::Decoded && preview.status == Status::Decoded &&
                          alike && changed,
                      "a film in PQ has its first picture tone mapped") ||
        !checks.check(bothShown && alikeOn && changedOn,
                      "and its pictures on its surface are too")) {
      base::logError(
          "pq.mp4: status %d, %08x from %08x, wanting %08x; on a surface %08x from %08x.",
          static_cast<int>(preview.status), colorAt(preview, 0.5f, 0.5f),
          colorAt(plain, 0.5f, 0.5f), converted(colorAt(plain, 0.5f, 0.5f)), surface.at(32, 32),
          plainly.at(32, 32));
    }
  }

  // A film only a media extension reads and decodes, the suite's MediaFixture
  // (apps/testsuite/sdk/media.cpp), plays through it as one the engine reads does: named by its
  // container and codecs, its first picture drawn, its pictures committed to its surface to its
  // end, and a seek. One whose extension ends in the middle stops there rather than waiting.
  {
    constexpr uint64_t kLength = kAviPictures * 100;
    preview = co_await previewer.decode(folder + "/extension.avi", 2048, 2048, 1);
    if (!checks.check(preview.status == Status::Decoded && preview.kind == Kind::Video &&
                          preview.format == "AVI, Uncompressed video, IMA ADPCM" &&
                          int(preview.width) == int(kAviWidth) &&
                          int(preview.height) == int(kAviHeight) &&
                          preview.length + 100 >= kLength && preview.length <= kLength + 100 &&
                          near(colorAt(preview, 0.5f, 0.5f), SK_ColorRED),
                      "a film a media extension reads and decodes is shown")) {
      base::logError("extension.avi: status %d, kind %d, format '%s', %ux%u, %llu ms, %08x.",
                     static_cast<int>(preview.status), static_cast<int>(preview.kind),
                     preview.format.c_str(), preview.width, preview.height,
                     static_cast<unsigned long long>(preview.length), colorAt(preview, 0.5f, 0.5f));
    } else {
      auto before = co_await previewer.playback(0);
      Surface surface(executor);
      checks.check(before && co_await previewer.present(std::move(surface.channel)) &&
                       co_await previewer.play(),
                   "a film an extension decodes plays on a surface");
      checks.check(co_await until(executor, [&surface] { return surface.commits >= 5; }),
                   "an extension's pictures are committed to the surface");
      auto since = before ? before->generation : 0;
      auto reached = Previewer::Played();
      for (int changes = 0; changes < 40 && !reached.playback.ended; ++changes) {
        auto played = co_await previewer.playback(since);
        if (!played) {
          break;
        }
        since = played->generation;
        reached = *played;
      }
      checks.check(reached.playback.ended && reached.playback.position + 200 >= kLength,
                   "a film an extension decodes plays to its end");
      (void)co_await previewer.seek(kLength / 2);
      auto sought = co_await previewer.playback(since);
      checks.check(sought && sought->playback.position + 110 >= kLength / 2 &&
                       sought->playback.position <= kLength / 2 + 110,
                   "a film an extension reads seeks");
    }

    preview = co_await previewer.decode(folder + "/ending.avi", 2048, 2048, 1);
    auto before = co_await previewer.playback(0);
    Surface surface(executor);
    auto playing = preview.status == Status::Decoded && before &&
                   co_await previewer.present(std::move(surface.channel)) &&
                   co_await previewer.play();
    auto since = before ? before->generation : 0;
    auto reached = Previewer::Played();
    for (int changes = 0; playing && changes < 40 && !reached.playback.ended; ++changes) {
      auto played = co_await previewer.playback(since);
      if (!played) {
        break;
      }
      since = played->generation;
      reached = *played;
    }
    checks.check(playing && reached.playback.ended && reached.playback.position < kLength,
                 "a film whose extension ends in the middle stops there");

    // A container no extension reads is named, with nothing to show.
    preview = co_await previewer.decode(folder + "/unread.flv", 2048, 2048, 1);
    checks.check(preview.status == Status::Unknown && preview.format == "Flash video",
                 "a container nothing reads is named");

    // An extension turned off in system.media is not used, from the next file opened, until it is
    // turned on again. The Media service follows the domain's file, which may take a moment.
    auto unused = false;
    if (checks.check(turnExtension(false), "an extension is turned off")) {
      for (int tries = 0; tries < 40 && !unused; ++tries) {
        preview = co_await previewer.decode(folder + "/extension.avi", 64, 64);
        unused = preview.status == Status::Unknown && preview.format == "AVI";
        if (!unused) {
          auto timer = base::Timer::create();
          timer.set(base::deadlineAfter(std::chrono::milliseconds(100)));
          (void)co_await base::Awaitable(executor, timer.handle());
        }
      }
    }
    checks.check(unused, "an extension turned off is not used");
    auto used = false;
    if (checks.check(turnExtension(true), "an extension is turned on again")) {
      for (int tries = 0; tries < 40 && !used; ++tries) {
        preview = co_await previewer.decode(folder + "/extension.avi", 64, 64);
        used = preview.status == Status::Decoded;
        if (!used) {
          auto timer = base::Timer::create();
          timer.set(base::deadlineAfter(std::chrono::milliseconds(100)));
          (void)co_await base::Awaitable(executor, timer.handle());
        }
      }
    }
    checks.check(used, "an extension turned on again is used");
  }

  // An archive lists what it holds, whatever compression it is in.
  struct Archived {
    const char *name;
    const char *format;
  };
  for (auto archived :
       {Archived{"docs.zip", "ZIP archive"}, Archived{"docs.7z", "7-Zip archive"},
        Archived{"docs.tar.gz", "tar archive, gzip"},
        Archived{"docs.tar.bz2", "tar archive, bzip2"}, Archived{"docs.tar.xz", "tar archive, xz"},
        Archived{"docs.tar.zst", "tar archive, Zstandard"}}) {
    preview = co_await previewer.decode(folder + "/" + archived.name, 2048, 2048, 1);
    // In whatever order the format keeps them, as 7-Zip keeps folders after files.
    auto find = [&preview](std::string_view path) -> const Preview::Entry * {
      for (const auto &entry : preview.entries) {
        if (entry.path == path) {
          return &entry;
        }
      }
      return nullptr;
    };
    const auto *readme = find("docs/readme.txt");
    const auto *notes = find("notes.txt");
    const auto *docs = find("docs/") ? find("docs/") : find("docs");
    auto listed = preview.entries.size() == 3 && docs && docs->folder && readme &&
                  !readme->folder && readme->size == 11u && readme->modified == 1700000000 &&
                  notes && notes->size == 5u;
    if (!checks.check(preview.status == Status::Decoded && preview.kind == Kind::Listing &&
                          preview.format == archived.format && listed && !preview.partial,
                      "an archive lists its entries, with their sizes and times")) {
      base::logError("%s: status %d, kind %d, format '%s', %zu entries.", archived.name,
                     static_cast<int>(preview.status), static_cast<int>(preview.kind),
                     preview.format.c_str(), preview.entries.size());
    }
  }
  preview = co_await previewer.decode(folder + "/many.tar", 2048, 2048, 1);
  checks.check(preview.kind == Kind::Listing &&
                   preview.entries.size() == ui::files::kLargestListing && preview.partial,
               "a long archive lists its first entries, and says it holds more");

  // A document kept as a Zip archive of its parts shows the picture it carries of itself, named by
  // its title and kind, or says what it is when it carries none.
  struct Carrying {
    const char *name;
    const char *format;
    const char *title;
    int width;
    SkColor left;
  };
  for (auto carrying : {Carrying{"report.docx", "Word document", "Report", 64, SK_ColorRED},
                        Carrying{"minutes.odt", "OpenDocument text", "Minutes", 64, SK_ColorRED},
                        Carrying{"book.epub", "EPUB book", "A Book", 64, SK_ColorRED},
                        Carrying{"comic.cbz", "comic book", "", 32, SK_ColorBLUE}}) {
    preview = co_await previewer.decode(folder + "/" + carrying.name, 2048, 2048, 1);
    if (!checks.check(preview.status == Status::Decoded && preview.kind == Kind::Carried &&
                          preview.format == carrying.format && preview.title == carrying.title &&
                          preview.image && preview.image->width() == carrying.width &&
                          near(colorAt(preview, 0.1f, 0.5f), carrying.left),
                      "a document shows the picture it carries, named by its title and kind")) {
      base::logError("%s: status %d, kind %d, format '%s', title '%s', %dx%d.", carrying.name,
                     static_cast<int>(preview.status), static_cast<int>(preview.kind),
                     preview.format.c_str(), preview.title.c_str(),
                     preview.image ? preview.image->width() : 0,
                     preview.image ? preview.image->height() : 0);
    }
  }
  preview = co_await previewer.decode(folder + "/sums.xlsx", 2048, 2048, 1);
  checks.check(preview.status == Status::Unknown && preview.format == "Excel workbook",
               "one carrying none says what it is");

  preview = co_await previewer.decode(text, 64, 64);
  checks.check(preview.status == Status::Decoded && preview.format == "Text" &&
                   preview.kind == Kind::Text && !preview.image &&
                   preview.text == "First line\nSecond\nThird \xc3\xa9\n" && !preview.partial,
               "text is read, without its byte order mark and with its line endings newlines");

  preview = co_await previewer.decode(binary, 64, 64);
  checks.check(preview.status == Status::Unknown && preview.text.empty(),
               "a file holding NUL is neither a picture nor text");

  preview = co_await previewer.decode(log, 64, 64);
  checks.check(preview.status == Status::Decoded && preview.format == "Text" && preview.partial &&
                   preview.text.size() == ui::files::kLargestPreviewText,
               "of a long text, only the start is read");

  preview = co_await previewer.decode(folder + "/not-there.png", 64, 64);
  checks.check(preview.status == Status::Missing, "a file not there is said to be missing");

  // A decode another overtakes answers Stopped, and the other decodes. The first has begun, as far
  // as its first wait, a turn of the executor before the second does, far too soon to have
  // finished.
  auto first = std::make_shared<Overtaken>();
  executor.spawn(overtaken(previewer, png, first));
  auto timer = base::Timer::create();
  auto until = [&](const bool &flag, std::chrono::milliseconds pause) -> base::Async<bool> {
    for (int tries = 0; tries < 500 && !flag; ++tries) {
      timer.setAfter(pause);
      (void)co_await base::Awaitable(executor, timer.handle());
    }
    co_return flag;
  };
  (void)co_await until(first->started, std::chrono::milliseconds(0));
  preview = co_await previewer.decode(jpeg, 64, 64);
  checks.check(preview.status == Status::Decoded && preview.format == "JPEG",
               "the decode overtaking another decodes");
  (void)co_await until(first->done, std::chrono::milliseconds(10));
  if (!checks.check(first->done && first->preview.status == Status::Stopped &&
                        !first->preview.image,
                    "the one overtaken answers that it was stopped")) {
    base::logError("Overtaken: done %d, status %d.", first->done,
                   static_cast<int>(first->preview.status));
  }
}
} // namespace
} // namespace desktop::preview_test

int usePreviews(std::string media) {
  using namespace desktop;
  using namespace desktop::preview_test;
  Checks checks;
  auto folder = "/tmp/previews-" + std::to_string(getpid());
  if (!checks.check(mkdir(folder.c_str(), 0700) == 0, "the pictures' folder is made")) {
    return checks.failures;
  }
  auto turned = turnedJpeg();
  auto extension = avi();
  auto ending = avi(kAviPictures / 2);
  // Flash video's header, with a picture and sound, and an empty first tag.
  const uint8_t unread[] = {'F', 'L', 'V', 1, 5, 0, 0, 0, 9, 0, 0, 0, 0};
  auto looping = gif(8, {SK_ColorRED, SK_ColorBLUE}, true);
  auto once = gif(8, {SK_ColorRED, SK_ColorBLUE}, false);
  // Two pages, each a red or blue rectangle inside a margin; a page of Helvetica, which it names
  // without embedding; and one whose encryption no empty password opens.
  std::vector<std::string> shapesObjects = {"<< /Type /Catalog /Pages 2 0 R >>",
                                            "<< /Type /Pages /Kids [3 0 R 5 0 R] /Count 2 >>"};
  for (const auto &part : page(3, "1 0 0 rg 20 10 160 80 re f")) {
    shapesObjects.push_back(part);
  }
  for (const auto &part : page(5, "0 0 1 rg 20 10 160 80 re f")) {
    shapesObjects.push_back(part);
  }
  auto shapesPdf = pdf(shapesObjects, "Shapes");
  std::vector<std::string> wordsObjects = {"<< /Type /Catalog /Pages 2 0 R >>",
                                           "<< /Type /Pages /Kids [3 0 R] /Count 1 >>"};
  for (const auto &part : page(3, "BT /F1 36 Tf 10 40 Td (Hello, PDF) Tj ET",
                               " /Resources << /Font << /F1 << /Type /Font /Subtype /Type1 "
                               "/BaseFont /Helvetica >> >> >>")) {
    wordsObjects.push_back(part);
  }
  auto wordsPdf = pdf(wordsObjects);
  std::vector<std::pair<std::string, std::string>> markup = {
      {"halves.svg", "<?xml version=\"1.0\"?>\n<svg xmlns=\"http://www.w3.org/2000/svg\" "
                     "width=\"60\" height=\"30\"><rect width=\"30\" height=\"30\" "
                     "fill=\"red\"/><rect x=\"30\" width=\"30\" height=\"30\" "
                     "fill=\"blue\"/></svg>\n"},
      {"boxed.svg", "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 40 20\"><rect "
                    "width=\"40\" height=\"20\" fill=\"#00ff00\"/></svg>"},
      {"words.svg", "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"200\" height=\"40\">"
                    "<text x=\"4\" y=\"30\" font-family=\"Noto Sans\" font-size=\"28\">"
                    "Hello, SVG</text></svg>"},
      {"page.xml", "<?xml version=\"1.0\"?>\n<page><title>Not a picture</title></page>\n"},
  };
  namespace recordings = test_recordings;
  std::string png(std::begin(test_pictures::kPng), std::end(test_pictures::kPng));
  std::string jpeg(std::begin(test_pictures::kJpeg), std::end(test_pictures::kJpeg));
  auto blueBmp = bitmap(32, 16, SK_ColorBLUE);
  std::string bmp(blueBmp.begin(), blueBmp.end());
  const std::string types = "<?xml version=\"1.0\"?><Types/>";
  std::vector<std::pair<std::string, std::vector<uint8_t>>> archives = {
      {"report.docx",
       recordings::zip({{"[Content_Types].xml", types},
                        {"word/document.xml", "<document/>"},
                        {"docProps/core.xml",
                         "<cp:coreProperties xmlns:cp=\"c\" xmlns:dc=\"d\"><dc:title>Report"
                         "</dc:title></cp:coreProperties>"},
                        {"docProps/thumbnail.jpeg", jpeg}})},
      {"sums.xlsx",
       recordings::zip({{"[Content_Types].xml", types}, {"xl/workbook.xml", "<workbook/>"}})},
      {"minutes.odt",
       recordings::zip({{"mimetype", "application/vnd.oasis.opendocument.text"},
                        {"meta.xml", "<office:document-meta xmlns:office=\"o\" xmlns:dc=\"d\">"
                                     "<office:meta><dc:title>Minutes</dc:title></office:meta>"
                                     "</office:document-meta>"},
                        {"Thumbnails/thumbnail.png", png}})},
      {"book.epub",
       recordings::zip(
           {{"mimetype", "application/epub+zip"},
            {"META-INF/container.xml",
             "<container><rootfiles><rootfile full-path=\"OEBPS/content.opf\"/></rootfiles>"
             "</container>"},
            {"OEBPS/content.opf",
             "<package xmlns:dc=\"d\"><metadata><dc:title>A Book</dc:title></metadata><manifest>"
             "<item id=\"cover\" href=\"images/cover.png\" properties=\"cover-image\"/>"
             "</manifest></package>"},
            {"OEBPS/images/cover.png", png}})},
      {"comic.cbz", recordings::zip({{"02.png", png}, {"01.bmp", bmp}})},
      {"docs.zip", recordings::archive(ARCHIVE_FORMAT_ZIP, ARCHIVE_FILTER_NONE)},
      {"docs.7z", recordings::archive(ARCHIVE_FORMAT_7ZIP, ARCHIVE_FILTER_NONE)},
      {"docs.tar.gz", recordings::archive(ARCHIVE_FORMAT_TAR_PAX_RESTRICTED, ARCHIVE_FILTER_GZIP)},
      {"docs.tar.bz2",
       recordings::archive(ARCHIVE_FORMAT_TAR_PAX_RESTRICTED, ARCHIVE_FILTER_BZIP2)},
      {"docs.tar.xz", recordings::archive(ARCHIVE_FORMAT_TAR_PAX_RESTRICTED, ARCHIVE_FILTER_XZ)},
      {"docs.tar.zst", recordings::archive(ARCHIVE_FORMAT_TAR_PAX_RESTRICTED, ARCHIVE_FILTER_ZSTD)},
      {"many.tar", recordings::archive(ARCHIVE_FORMAT_TAR_USTAR, ARCHIVE_FILTER_NONE,
                                       ui::files::kLargestListing + 1)},
  };
  auto tone = recordings::tone(44100, 22050);
  std::vector<uint8_t> cover(std::begin(test_pictures::kPng), std::end(test_pictures::kPng));
  std::vector<std::pair<std::string, std::vector<uint8_t>>> sounds = {
      {"tone.wav", recordings::wav(44100, tone, "A tone")},
      {"tone.aiff", recordings::aiff(44100, tone)},
      {"tone.flac", recordings::flac(44100, tone, "Flac tone", cover)},
      {"silence.mp3", recordings::mp3(20, "Silence", cover)},
      {"tone.ogg", recordings::vorbis(44100, tone, "Vorbis tone")},
      {"tone.opus", recordings::opus(recordings::tone(48000, 24000), "Opus tone")},
  };
  auto lockedPdf =
      pdf(shapesObjects, {},
          " /Encrypt << /Filter /Standard /V 1 /R 2 /P -4 /O <" + std::string(64, 'a') + "> /U <" +
              std::string(64, 'b') + "> >> /ID [<00> <00>]");
  auto green = bitmap(40, 20, SK_ColorGREEN);
  const char text[] = "\xef\xbb\xbf"
                      "First line\r\nSecond\rThird \xc3\xa9\n";
  const uint8_t binary[] = {'b', 'i', 'n', 0, 1, 2, 3, '\n'};
  std::string log;
  while (log.size() <= ui::files::kLargestPreviewText) {
    log += "A line of the log, which goes on for a while.\n";
  }
  checks.check(
      write(folder + "/halves.png", test_pictures::kPng, sizeof(test_pictures::kPng)) &&
          write(folder + "/halves.jpg", test_pictures::kJpeg, sizeof(test_pictures::kJpeg)) &&
          !turned.empty() && write(folder + "/turned.jpg", turned.data(), turned.size()) &&
          write(folder + "/green.bmp", green.data(), green.size()) &&
          write(folder + "/looping.gif", looping.data(), looping.size()) &&
          write(folder + "/once.gif", once.data(), once.size()) &&
          write(folder + "/shapes.pdf", reinterpret_cast<const uint8_t *>(shapesPdf.data()),
                shapesPdf.size()) &&
          write(folder + "/words.pdf", reinterpret_cast<const uint8_t *>(wordsPdf.data()),
                wordsPdf.size()) &&
          write(folder + "/locked.pdf", reinterpret_cast<const uint8_t *>(lockedPdf.data()),
                lockedPdf.size()) &&
          std::all_of(markup.begin(), markup.end(),
                      [&folder](const auto &file) {
                        return write(folder + "/" + file.first,
                                     reinterpret_cast<const uint8_t *>(file.second.data()),
                                     file.second.size());
                      }) &&
          std::all_of(archives.begin(), archives.end(),
                      [&folder](const auto &file) {
                        return !file.second.empty() &&
                               write(folder + "/" + file.first, file.second.data(),
                                     file.second.size());
                      }) &&
          std::all_of(sounds.begin(), sounds.end(),
                      [&folder](const auto &sound) {
                        return !sound.second.empty() &&
                               write(folder + "/" + sound.first, sound.second.data(),
                                     sound.second.size());
                      }) &&
          write(folder + "/extension.avi", extension.data(), extension.size()) &&
          write(folder + "/ending.avi", ending.data(), ending.size()) &&
          write(folder + "/unread.flv", unread, sizeof(unread)) &&
          write(folder + "/notes.txt", reinterpret_cast<const uint8_t *>(text), sizeof(text) - 1) &&
          write(folder + "/binary.dat", binary, sizeof(binary)) &&
          write(folder + "/long.log", reinterpret_cast<const uint8_t *>(log.data()), log.size()),
      "the pictures are written");

  auto left = extensionIsOff();
  if (left) {
    base::logInfo("The media extension was off, as a run that was stopped leaves it.");
    checks.check(turnExtension(true), "an extension left off is turned on");
  }
  extensionSound(checks, left);

  {
    base::Executor executor;
    if (!checks.check(executor.valid(), "an executor is made")) {
      return checks.failures;
    }
    ui::files::Previewer previewer(executor);
    executor.spawn(run(executor, previewer, checks, folder, std::move(media)));
    executor.run();
    previewer.stop();
    executor.drain();
  }

  // Everything the checks wrote.
  if (auto *directory = opendir(folder.c_str())) {
    while (auto *entry = readdir(directory)) {
      std::string name = entry->d_name;
      if (name != "." && name != "..") {
        unlink((folder + "/" + name).c_str());
      }
    }
    closedir(directory);
  }
  rmdir(folder.c_str());
  return checks.failures;
}
