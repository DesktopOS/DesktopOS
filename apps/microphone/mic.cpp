/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Microphones from a command line
 *   Desktop Microphone Command
 **********************************************************/
#include "recording.h"

#include <algorithm>
#include <base/clock.h>
#include <base/registry.h>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

// Lists the machine's microphones, records with one, measures what one sends, and mutes them. See
// services/microphones.md.
namespace {
using namespace desktop;

constexpr unsigned kDefaultSeconds = 5;
constexpr unsigned kLongestSeconds = 24 * 3600;

volatile sig_atomic_t interrupted = 0;

struct Options {
  std::string command = "list";
  std::string file;
  std::optional<unsigned> seconds;
  std::optional<double> level;
  std::string microphone;
  microphone::Format format;
};

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: mic [list]\n");
  fprintf(out, "       mic record FILE [SECONDS] [--input NAME] [--rate HZ] [--channels N]\n");
  fprintf(out, "       mic test [SECONDS] [--input NAME]\n");
  fprintf(out, "       mic use NAME\n");
  fprintf(out, "       mic level [PERCENT]\n");
  fprintf(out, "       mic mute | unmute\n");
  fprintf(out, "  list    list the microphones, the one in use marked (the default)\n");
  fprintf(out, "  record  save sound to FILE as WAV, for SECONDS or until Ctrl+C\n");
  fprintf(out, "  test    show how loud the sound is over SECONDS (default 5)\n");
  fprintf(out, "  use     record from this microphone while it is connected\n");
  fprintf(out, "  level   show or set the level, 0 to 100 (50 is the microphone's own)\n");
  fprintf(out, "  mute    give every program silence\n");
  fprintf(out, "  --input NAME   the microphone's name or the start of it (default: the one in "
               "use)\n");
  fprintf(out, "  --rate HZ      samples a second, 8000 to 192000 (default 48000)\n");
  fprintf(out, "  --channels N   1 or 2 (default 1)\n");
  return status;
}

uint64_t now() {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                   base::MonotonicClock::now().time_since_epoch())
                                   .count());
}

template <typename Number> bool parse(std::string_view text, Number &number) {
  auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
  return (error == std::errc()) && (end == text.data() + text.size());
}

// A sample's or a sound's height below the loudest there is.
double decibels(double height) { return 20 * std::log10(std::max(height, 1.0) / 32768); }

// A WAV file, whose header is brought up to date as sound is written, so that one cut short plays.
class Wav {
public:
  bool open(const std::string &path, const microphone::Format &format) {
    file_ = fopen(path.c_str(), "wb");
    format_ = format;
    return file_ && header();
  }
  bool add(std::span<const int16_t> samples) {
    if (fwrite(samples.data(), sizeof(int16_t), samples.size(), file_) != samples.size()) {
      return false;
    }
    bytes_ += static_cast<uint32_t>(samples.size_bytes());
    return true;
  }
  // The header says how much there is, and what is written is in the file.
  bool header() {
    struct {
      char riff[4] = {'R', 'I', 'F', 'F'};
      uint32_t length;
      char wave[8] = {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '};
      uint32_t formatLength = 16;
      uint16_t kind = 1, channels;
      uint32_t rate, byteRate;
      uint16_t frameBytes, bits = 16;
      char data[4] = {'d', 'a', 't', 'a'};
      uint32_t bytes;
    } header;
    static_assert(sizeof(header) == 44);
    header.length = bytes_ + sizeof(header) - 8;
    header.channels = static_cast<uint16_t>(format_.channels);
    header.rate = format_.rate;
    header.frameBytes = static_cast<uint16_t>(format_.channels * 2);
    header.byteRate = format_.rate * header.frameBytes;
    header.bytes = bytes_;
    return !fseek(file_, 0, SEEK_SET) && (fwrite(&header, sizeof(header), 1, file_) == 1) &&
           !fseek(file_, 0, SEEK_END) && !fflush(file_);
  }
  bool full() const { return bytes_ > 0xf0000000; }
  bool close() {
    auto written = header();
    return !fclose(file_) && written;
  }

private:
  FILE *file_ = nullptr;
  microphone::Format format_;
  uint32_t bytes_ = 0;
};

int failed(const char *what, SystemCallError status) {
  fprintf(stderr, "mic: %s: %s.\n", what, microphone::why(status).c_str());
  return 1;
}

struct Listed {
  std::vector<microphone::Microphone> microphones;
  std::string chosen;
};

// The microphone whose name is `name` or starts with it, or whose identity it is.
const microphone::Microphone *find(const Listed &listed, const std::string &name) {
  auto exact = std::ranges::find(listed.microphones, name, &microphone::Microphone::name);
  if (exact != listed.microphones.end()) {
    return &*exact;
  }
  for (const auto &each : listed.microphones) {
    if (each.name.starts_with(name) || (each.identity == name)) {
      return &each;
    }
  }
  fprintf(stderr, "mic: there is no microphone \"%s\".\n", name.c_str());
  return nullptr;
}

base::Async<int> record(microphone::Recording &recording, const Options &options) {
  Wav file;
  if (!file.open(options.file, options.format)) {
    perror(("mic: could not write " + options.file).c_str());
    co_return 1;
  }
  uint64_t frames = 0, wanted = uint64_t{options.seconds.value_or(0)} * options.format.rate,
           stamped = 0;
  bool muted = false;
  int result = 0;
  std::vector<int16_t> silence(size_t{options.format.frames} * options.format.channels);
  while (!interrupted && (!wanted || (frames < wanted)) && !file.full()) {
    microphone::Sound sound;
    if (auto status = co_await recording.next(sound); status != SystemCallError::kSuccess) {
      result = failed("recording ended early", status);
      break;
    }
    // Sound that was lost is silence, so what follows is not early.
    auto written = true;
    while (written && (frames < sound.position)) {
      auto some = std::min<uint64_t>(sound.position - frames, options.format.frames);
      written = file.add(std::span(silence).first(some * options.format.channels));
      frames += some;
    }
    written = written && file.add(sound.samples);
    frames += options.format.frames;
    if (written && (frames - stamped >= options.format.rate)) {
      written = file.header();
      stamped = frames;
    }
    if (!written) {
      perror(("mic: could not write " + options.file).c_str());
      result = 1;
      break;
    }
    if (sound.muted && !std::exchange(muted, true)) {
      fprintf(stderr, "mic: the microphone is muted.\n");
    }
  }
  if (!file.close() && !result) {
    perror(("mic: could not write " + options.file).c_str());
    result = 1;
  }
  if (!result) {
    printf("%s: %.1f s\n", options.file.c_str(), static_cast<double>(frames) / options.format.rate);
  }
  co_return result;
}

base::Async<int> measure(microphone::Recording &recording, const Options &options) {
  const auto &format = options.format;
  auto seconds = options.seconds.value_or(kDefaultSeconds);
  auto began = now();
  uint64_t frames = 0, first = 0, firstPosition = 0, expected = 0, lost = 0, late = 0, count = 0;
  // Over the part of a second a line shows.
  constexpr unsigned kLines = 5;
  double squares = 0, highest = 0;
  uint64_t taken = 0;
  while (!interrupted && (frames < uint64_t{seconds} * format.rate)) {
    microphone::Sound sound;
    if (auto status = co_await recording.next(sound); status != SystemCallError::kSuccess) {
      co_return failed("the test ended early", status);
    }
    late = std::max(late, now() - std::min(now(), sound.time));
    if (!count++) {
      first = sound.time;
      firstPosition = sound.position;
      printf("The first sound was taken after %.0f ms.\n",
             static_cast<double>(first - std::min(first, began)) / 1e3);
    } else {
      lost += sound.position - expected;
    }
    expected = sound.position + format.frames;
    frames += format.frames;
    for (auto sample : sound.samples) {
      squares += double(sample) * sample;
      highest = std::max(highest, std::abs(double(sample)));
      ++taken;
    }
    if (taken >= format.rate * format.channels / kLines) {
      auto loud = decibels(std::sqrt(squares / static_cast<double>(taken)));
      constexpr int kWidth = 40;
      auto bar = std::clamp(static_cast<int>((loud + 80) / 80 * kWidth), 0, kWidth);
      printf("%-*s %4.0f dB, peak %4.0f dB%s\n", kWidth, std::string(bar, '#').c_str(), loud,
             decibels(highest), sound.muted ? ", muted" : "");
      fflush(stdout);
      squares = highest = 0;
      taken = 0;
    }
  }
  if (!count) {
    co_return 0;
  }
  printf("%llu frames in %llu periods, %llu lost, longest delay %.0f ms\n",
         static_cast<unsigned long long>(expected - firstPosition),
         static_cast<unsigned long long>(count), static_cast<unsigned long long>(lost),
         static_cast<double>(late) / 1e3);
  co_return 0;
}

// Muting, the level and which microphone is used, which go through the system's own connection.
base::Async<int> change(base::Executor &executor, const Options &options, const Listed &listed) {
  auto opened = co_await base::openService(executor, "microphone.control");
  if (!opened.ok()) {
    co_return failed("could not reach the microphones", opened.status());
  }
  base::rpc::Client transport(executor, opened.handles.service.take(),
                              rpc::MicrophoneControl::kInterfaceId);
  rpc::MicrophoneControl::Client control(transport);
  transport.start();
  int result = 0;
  auto status = SystemCallError::kSuccess;
  if (options.command == "use") {
    const auto *chosen = find(listed, options.microphone);
    result = chosen ? 0 : 1;
    if (chosen) {
      auto request = control.chooseRequest();
      request.setIdentity(chosen->identity.c_str());
      status = (co_await request.send()).status();
    }
  } else if (options.command != "level") {
    auto request = control.setMutedRequest();
    request.setMuted(options.command == "mute");
    status = (co_await request.send()).status();
  } else if (options.level) {
    auto request = control.setLevelRequest();
    request.setLevel(*options.level);
    status = (co_await request.send()).status();
  } else {
    auto state = co_await control.stateRequest().send();
    status = state.status();
    if (state.ok()) {
      printf("%.0f%%%s\n", state.results().getLevel(),
             state.results().getMuted() ? " (muted)" : "");
    }
  }
  transport.stop();
  co_return status == SystemCallError::kSuccess ? result : failed("it did not work", status);
}

base::Async<int> perform(base::Executor &executor, const Options &options) {
  microphone::Recording recording(executor);
  if (auto status = co_await recording.open(); status != SystemCallError::kSuccess) {
    co_return failed("could not reach the microphones", status);
  }
  Listed listed;
  uint32_t generation = 0;
  if (auto status = co_await recording.list(generation, listed.microphones, listed.chosen);
      status != SystemCallError::kSuccess) {
    co_return failed("could not list the microphones", status);
  }
  if (options.command == "list") {
    for (const auto &each : listed.microphones) {
      printf("%c %s  %s\n", each.identity == listed.chosen ? '*' : ' ', each.name.c_str(),
             each.identity.c_str());
    }
    if (listed.microphones.empty()) {
      printf("No microphones.\n");
    }
    co_return 0;
  }
  if ((options.command != "record") && (options.command != "test")) {
    co_return co_await change(executor, options, listed);
  }

  const auto *chosen = options.microphone.empty() ? nullptr : find(listed, options.microphone);
  if (!chosen && !options.microphone.empty()) {
    co_return 1;
  }
  if (auto status = co_await recording.start(chosen ? chosen->identity : "", options.format);
      status != SystemCallError::kSuccess) {
    co_return failed("could not record", status);
  }
  auto result = (options.command == "record") ? co_await record(recording, options)
                                              : co_await measure(recording, options);
  (void)co_await recording.stop();
  co_return result;
}

base::Task run(base::Executor &executor, const Options &options, int &result) {
  result = co_await perform(executor, options);
  executor.stop();
}

std::optional<Options> parse(int argc, char *argv[]) {
  Options options;
  std::vector<std::string_view> words;
  bool formatted = false, named = false;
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
    if (word == "--input") {
      options.microphone = value;
      named = true;
    } else if ((word == "--rate") && parse(value, options.format.rate) &&
               (options.format.rate >= 8000) && (options.format.rate <= 192000)) {
      formatted = true;
    } else if ((word == "--channels") && parse(value, options.format.channels) &&
               ((options.format.channels == 1) || (options.format.channels == 2))) {
      formatted = true;
    } else {
      return std::nullopt;
    }
  }
  options.format.frames = options.format.rate / 100;
  if (!words.empty()) {
    options.command = words[0];
  }
  auto count = std::max<size_t>(words.size(), 1) - 1;
  auto records = options.command == "record", tests = options.command == "test";
  if ((formatted && !records) || (named && !records && !tests)) {
    return std::nullopt;
  }
  auto seconds = [&](size_t at) {
    unsigned value = 0;
    if (words.size() <= at) {
      return true;
    }
    if (!parse(words[at], value) || !value || (value > kLongestSeconds)) {
      return false;
    }
    options.seconds = value;
    return true;
  };
  bool valid = false;
  if (records) {
    valid = (count >= 1) && (count <= 2) && seconds(2);
    options.file = valid ? words[1] : "";
  } else if (tests) {
    valid = (count <= 1) && seconds(1);
  } else if (options.command == "use") {
    valid = count == 1;
    options.microphone = valid ? words[1] : "";
  } else if (options.command == "level") {
    unsigned level = 0;
    valid = !count || ((count == 1) && parse(words[1], level) && (level <= 100));
    if (valid && count) {
      options.level = level;
    }
  } else {
    valid = !count && ((options.command == "list") || (options.command == "mute") ||
                       (options.command == "unmute"));
  }
  return valid ? std::optional(options) : std::nullopt;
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
    fprintf(stderr, "mic: could not create an executor.\n");
    return 1;
  }
  if ((options->command == "record") || (options->command == "test")) {
    struct sigaction action{};
    action.sa_handler = [](int) { interrupted = 1; };
    sigaction(SIGINT, &action, nullptr);
  }
  int result = 1;
  executor.spawn(run(executor, *options, result));
  executor.run();
  executor.drain();
  return result;
}
