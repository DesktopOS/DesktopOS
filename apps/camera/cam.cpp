/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   cam
 *   Desktop Camera Utilities
 **********************************************************/
#include "picture.h"
#include "stream.h"

#include <algorithm>
#include <base/clock.h>
#include <base/executor.h>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <optional>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

// Lists the machine's cameras, takes a picture with one, and measures what one sends. See
// drivers/camera.md.
namespace {
using namespace desktop;

uint64_t now() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                   base::MonotonicClock::now().time_since_epoch())
                                   .count());
}

constexpr unsigned kDefaultSeconds = 5;
constexpr unsigned kLongestSeconds = 3600;

// Cameras set their exposure over their first pictures, so the one kept comes after these.
constexpr unsigned kSettling = 15;

struct Options {
  std::string command = "list";
  std::string file;
  unsigned seconds = kDefaultSeconds;
  std::string camera;
  camera::Size size;
  std::optional<size_t> format;
};

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: cam [list]\n");
  fprintf(out, "       cam photo FILE [--camera NAME] [--size WxH] [--format N]\n");
  fprintf(out, "       cam test [SECONDS] [--camera NAME] [--size WxH] [--format N]\n");
  fprintf(out, "  list   list the cameras and their numbered formats (the default)\n");
  fprintf(out, "  photo  save a picture to FILE as JPEG\n");
  fprintf(out, "  test   show pictures a second, losses and delays over SECONDS (default 5)\n");
  fprintf(out, "  --camera NAME  the camera's name or the start of it (default: the first)\n");
  fprintf(out, "  --size WxH     the picture size, such as 1280x720 (default: the largest at 24\n");
  fprintf(out, "                 pictures a second or more)\n");
  fprintf(out, "  --format N     the format numbered N in the list\n");
  return status;
}

template <typename Number> bool parse(std::string_view text, Number &number) {
  auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
  return (error == std::errc()) && (end == text.data() + text.size());
}

bool parseSize(std::string_view text, camera::Size &size) {
  auto cross = text.find('x');
  return (cross != std::string_view::npos) && parse(text.substr(0, cross), size.width) &&
         parse(text.substr(cross + 1), size.height) && size.width && size.height;
}

void print(const camera::Camera &camera) {
  printf("%s%s  %s\n", camera.name.c_str(), camera.infrared ? " (infrared)" : "",
         camera.identity.c_str());
  for (size_t index = 0; index < camera.formats.size(); ++index) {
    const auto &format = camera.formats[index];
    auto size = std::to_string(format.width) + "x" + std::to_string(format.height);
    printf("  %3zu  %-10s %-12s", index, size.c_str(), nameOf(format.encoding));
    for (size_t each = 0; each < format.intervals.size(); ++each) {
      printf("%s%.4g", each ? ", " : "", 1e6 / std::max(1u, format.intervals[each]));
    }
    printf(" a second\n");
  }
}

bool write(const std::string &path, const std::vector<uint8_t> &bytes) {
  auto file = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (file < 0) {
    return false;
  }
  size_t written = 0;
  while (written < bytes.size()) {
    auto count = ::write(file, bytes.data() + written, bytes.size() - written);
    if (count <= 0) {
      break;
    }
    written += static_cast<size_t>(count);
  }
  return !close(file) && (written == bytes.size());
}

// The camera asked for, or the first a person would want.
const camera::Camera *find(const std::vector<camera::Camera> &cameras, const std::string &name) {
  for (const auto &camera : cameras) {
    if (name.empty() ? !camera.infrared
                     : (camera.name.starts_with(name) || (camera.identity == name))) {
      return &camera;
    }
  }
  return (name.empty() && !cameras.empty()) ? &cameras.front() : nullptr;
}

base::Async<int> takePhoto(camera::Stream &stream, const Options &options) {
  std::vector<uint8_t> file;
  for (unsigned index = 0; (index < kSettling) || file.empty(); ++index) {
    camera::Picture picture;
    if (auto status = co_await stream.next(picture); status != SystemCallError::kSuccess) {
      fprintf(stderr, "cam: could not take a picture: %s.\n", camera::why(status).c_str());
      co_return 1;
    }
    if (index + 1 >= kSettling) {
      file = camera::encode(stream.format(), picture.bytes);
      if (file.empty() && (index > kSettling * 4)) {
        fprintf(stderr, "cam: the camera sends pictures that cannot be read.\n");
        co_return 1;
      }
    }
  }
  if (!write(options.file, file)) {
    perror(("cam: could not write " + options.file).c_str());
    co_return 1;
  }
  printf("%s: %ux%u, %zu KB\n", options.file.c_str(), stream.format().width, stream.format().height,
         (file.size() + 1023) / 1024);
  co_return 0;
}

base::Async<int> measure(camera::Stream &stream, const Options &options) {
  auto began = now();
  auto until = began + uint64_t{options.seconds} * 1'000'000;
  uint64_t count = 0, bytes = 0, broken = 0, first = 0, last = 0, firstSequence = 0,
           lastSequence = 0, longest = 0, late = 0, decoding = 0;
  const auto &format = stream.format();
  std::vector<uint8_t> samples(size_t{format.width} * format.height * 3 / 2);
  camera::Planes planes{samples.data(), format.width,
                        samples.data() + size_t{format.width} * format.height, format.width};
  while (now() < until) {
    camera::Picture picture;
    if (auto status = co_await stream.next(picture); status != SystemCallError::kSuccess) {
      fprintf(stderr, "cam: the test ended early: %s.\n", camera::why(status).c_str());
      break;
    }
    auto arrived = now();
    if (!count) {
      first = picture.time;
      firstSequence = picture.sequence;
    } else {
      longest = std::max(longest, picture.time - last);
    }
    last = picture.time;
    lastSequence = picture.sequence;
    late = std::max(late, arrived - picture.time);
    bytes += picture.bytes.size();
    broken += !camera::draw(format, picture.bytes, planes, false);
    decoding += now() - arrived;
    ++count;
  }
  if (!count) {
    fprintf(stderr, "cam: no pictures came.\n");
    co_return 1;
  }
  auto span = std::max<uint64_t>(1, last - first);
  printf("%llu pictures, %.1f a second, the first after %.0f ms\n",
         static_cast<unsigned long long>(count), static_cast<double>(count - 1) * 1e6 / span,
         static_cast<double>(first - std::min(first, began)) / 1e3);
  printf("%llu missed, %llu unreadable\n",
         static_cast<unsigned long long>(lastSequence - firstSequence + 1 - count),
         static_cast<unsigned long long>(broken));
  printf("%.0f KB a picture, %.1f MB a second\n", static_cast<double>(bytes) / count / 1024,
         static_cast<double>(bytes) / 1048576 * 1e6 / span);
  printf("longest gap %.0f ms, longest delay %.0f ms, decoding %.1f ms\n",
         static_cast<double>(longest) / 1e3, static_cast<double>(late) / 1e3,
         static_cast<double>(decoding) / 1e3 / count);
  co_return broken ? 1 : 0;
}

base::Async<int> perform(base::Executor &executor, const Options &options) {
  camera::Stream stream(executor);
  if (auto status = co_await stream.open(); status != SystemCallError::kSuccess) {
    fprintf(stderr, "cam: could not reach the cameras: %s.\n", camera::why(status).c_str());
    co_return 1;
  }
  uint32_t generation = 0;
  std::vector<camera::Camera> cameras;
  if (auto status = co_await stream.list(generation, cameras);
      status != SystemCallError::kSuccess) {
    fprintf(stderr, "cam: could not list the cameras: %s.\n", camera::why(status).c_str());
    co_return 1;
  }
  if (options.command == "list") {
    for (const auto &camera : cameras) {
      print(camera);
    }
    if (cameras.empty()) {
      printf("No cameras.\n");
    }
    co_return 0;
  }

  const auto *chosen = find(cameras, options.camera);
  if (!chosen) {
    if (cameras.empty()) {
      fprintf(stderr, "cam: there is no camera.\n");
    } else {
      fprintf(stderr, "cam: there is no camera \"%s\".\n", options.camera.c_str());
    }
    co_return 1;
  }
  auto format = options.format
                    ? options.format
                    : camera::choose(chosen->formats, options.size.width, options.size.height);
  if (!format || (*format >= chosen->formats.size())) {
    fprintf(stderr, "cam: %s has no such format.\n", chosen->name.c_str());
    co_return 1;
  }
  auto status = co_await stream.start(*chosen, *format);
  if (status != SystemCallError::kSuccess) {
    fprintf(stderr, "cam: could not start %s: %s.\n", chosen->name.c_str(),
            camera::why(status).c_str());
    co_return 1;
  }
  const auto &started = stream.format();
  printf("%s, %ux%u %s\n", chosen->name.c_str(), started.width, started.height,
         nameOf(started.encoding));
  auto result = (options.command == "photo") ? co_await takePhoto(stream, options)
                                             : co_await measure(stream, options);
  (void)co_await stream.stop();
  co_return result;
}

base::Task run(base::Executor &executor, const Options &options, int &result) {
  result = co_await perform(executor, options);
  executor.stop();
}

std::optional<Options> parse(int argc, char *argv[]) {
  Options options;
  std::vector<std::string_view> words;
  for (int index = 1; index < argc; ++index) {
    std::string_view word = argv[index];
    if (!word.starts_with("--")) {
      words.push_back(word);
      continue;
    }
    if (++index >= argc) {
      return std::nullopt;
    }
    std::string_view value = argv[index];
    size_t format = 0;
    if (word == "--camera") {
      options.camera = value;
    } else if ((word == "--size") && parseSize(value, options.size)) {
      continue;
    } else if ((word == "--format") && parse(value, format)) {
      options.format = format;
    } else {
      return std::nullopt;
    }
  }
  if (!words.empty()) {
    options.command = words[0];
  }
  auto valid =
      (options.command == "list") ? (words.size() <= 1)
      : (options.command == "photo")
          ? (words.size() == 2)
          : (options.command == "test") &&
                ((words.size() == 1) || ((words.size() == 2) && parse(words[1], options.seconds) &&
                                         options.seconds && (options.seconds <= kLongestSeconds)));
  if (!valid) {
    return std::nullopt;
  }
  if (options.command == "photo") {
    options.file = words[1];
  }
  return options;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  if ((argc == 2) &&
      ((std::string_view(argv[1]) == "--help") || (std::string_view(argv[1]) == "-h"))) {
    return usage(0);
  }
  auto options = parse(argc, argv);
  if (!options) {
    return usage(2);
  }
  base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "cam: could not create an executor.\n");
    return 1;
  }
  int result = 1;
  executor.spawn(run(executor, *options, result));
  executor.run();
  executor.drain();
  return result;
}
