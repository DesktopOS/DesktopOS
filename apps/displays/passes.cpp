/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Watches the compositor's passes
 *   Desktop Applications
 **********************************************************/
#include <algorithm>
#include <base/async.h>
#include <base/executor.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <vector>
#include <window.capnp.h>
#include <window.rpc.h>

// passes [-o output] [seconds]: the compositor's composition passes on one output, the primary
// unless told otherwise, for ten seconds unless told otherwise: a line each second, then how long
// passes took and how far apart they began. See services/windows.md, Measuring composition.
namespace {

using desktop::SystemCallError;

// How often the record is read. It holds an output's last 1024 passes, many seconds of them.
constexpr long kReadsPerSecond = 4;

int usage(int status) {
  auto *output = status ? stderr : stdout;
  fprintf(output, "usage: passes [-o output] [seconds]\n");
  fprintf(output, "  Watches the compositor's passes on an output, the primary unless -o names\n");
  fprintf(output, "  another by the identifier listed first, for 1 to 3600 seconds, ten unless\n");
  fprintf(output, "  told otherwise. Passes that drew nothing are not recorded.\n");
  return status;
}

struct Pass {
  uint64_t sequence;
  uint64_t began;
  uint32_t composite;
  uint32_t present;
  uint32_t gpu;
  uint32_t margin;
  uint64_t pixels;
  bool scannedOut;
  bool missed;
};

// "0.42" for 420 microseconds.
std::string milliseconds(double microseconds) {
  char text[32];
  snprintf(text, sizeof(text), "%.2f", microseconds / 1000.0);
  return text;
}

// The value a fraction of the way through `values`, which it sorts.
double at(std::vector<double> &values, double fraction) {
  std::ranges::sort(values);
  auto index = static_cast<size_t>(fraction * static_cast<double>(values.size() - 1) + 0.5);
  return values[index];
}

// "8.29" for 8,294,400 pixels.
std::string megapixels(double pixels) {
  char text[32];
  snprintf(text, sizeof(text), "%.2f", pixels / 1e6);
  return text;
}

// "median 0.42, 90% 0.80, most 1.20 ms" by default, or "none" for nothing.
std::string spread(std::vector<double> values, std::string (*format)(double) = milliseconds,
                   const char *unit = "ms") {
  if (values.empty()) {
    return "none";
  }
  return "median " + format(at(values, 0.5)) + ", 90% " + format(at(values, 0.9)) + ", most " +
         format(at(values, 1.0)) + " " + unit;
}

// What a stretch of passes did, as a line.
std::string describe(const std::vector<Pass> &passes) {
  if (passes.empty()) {
    return "no passes";
  }
  size_t scanned = 0;
  size_t missed = 0;
  std::vector<double> drawn;
  std::vector<double> pixels;
  std::vector<double> gpu;
  std::vector<double> present;
  for (const auto &pass : passes) {
    scanned += pass.scannedOut ? 1 : 0;
    missed += pass.missed ? 1 : 0;
    if (!pass.scannedOut) {
      drawn.push_back(pass.composite);
      pixels.push_back(static_cast<double>(pass.pixels));
      if (pass.gpu) {
        gpu.push_back(pass.gpu);
      }
    }
    present.push_back(pass.present);
  }
  std::string text = std::to_string(passes.size()) + " passes";
  if (scanned) {
    text += " (" + std::to_string(scanned) + " scanned out)";
  }
  if (missed) {
    text += ", " + std::to_string(missed) + " missed their refresh";
  }
  if (!drawn.empty()) {
    text += "; median " + megapixels(at(pixels, 0.5)) + " MP, recording median " +
            milliseconds(at(drawn, 0.5)) + " ms";
  }
  if (!gpu.empty()) {
    text += ", GPU median " + milliseconds(at(gpu, 0.5)) + " ms, most " +
            milliseconds(at(gpu, 1.0)) + " ms";
  }
  text += ", presenting median " + milliseconds(at(present, 0.5)) + " ms, most " +
          milliseconds(at(present, 1.0)) + " ms";
  return text;
}

struct Options {
  std::optional<uint32_t> output;
  unsigned seconds = 10;
};

// Reads the passes after `since` into `into`, and the last sequence seen into `since`.
desktop::base::Async<SystemCallError> read(desktop::rpc::Compositor::Client &compositor,
                                           std::optional<uint32_t> output, uint64_t &since,
                                           std::vector<Pass> *into) {
  auto request = compositor.passesRequest();
  request.setSince(since);
  if (output) {
    request.setOutput(*output);
  }
  auto answer = co_await request.send();
  if (!answer.ok()) {
    co_return answer.status();
  }
  for (auto pass : answer.results().getPasses()) {
    since = std::max(since, pass.getSequence());
    if (into) {
      into->push_back({pass.getSequence(), pass.getBegan(), pass.getCompositeMicroseconds(),
                       pass.getPresentMicroseconds(), pass.getGpuMicroseconds(),
                       pass.getMarginMicroseconds(), pass.getPixels(), pass.getScannedOut(),
                       pass.getMissedRefresh()});
    }
  }
  co_return SystemCallError::kSuccess;
}

// The outputs in use, one a line, marking the one watched.
desktop::base::Async<bool> listOutputs(desktop::rpc::Compositor::Client &compositor,
                                       std::optional<uint32_t> watched) {
  auto request = compositor.outputsRequest();
  request.setSince(0);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    fprintf(stderr, "passes: the compositor would not list its outputs (%ld).\n",
            static_cast<long>(answer.status()));
    co_return false;
  }
  for (auto output : answer.results().getOutputs()) {
    printf("%s %u %s", (watched && (*watched == output.getIdentifier())) ? "*" : " ",
           output.getIdentifier(), output.getConnector().cStr());
    if (output.getName().size()) {
      printf(", %s", output.getName().cStr());
    }
    if (output.getInUse()) {
      printf(", %ux%u", output.getPixelWidth(), output.getPixelHeight());
      if (auto refresh = output.getRefreshMillihertz()) {
        printf(" at %u.%03u Hz", refresh / 1000, refresh % 1000);
      }
    } else {
      printf(", not in use");
    }
    printf("\n");
  }
  co_return true;
}

desktop::base::Task watch(desktop::base::Executor &executor, Options options, int &result) {
  result = 1;
  auto opened = co_await desktop::base::openService(executor, "windows");
  if (!opened.ok()) {
    fprintf(stderr, "passes: the compositor could not be reached (%ld).\n",
            static_cast<long>(opened.status()));
    executor.stop();
    co_return;
  }
  desktop::base::rpc::Client transport(executor, opened.handles.service.take(),
                                       desktop::rpc::Compositor::kInterfaceId);
  desktop::rpc::Compositor::Client compositor(transport);
  transport.start();

  // What came before is not this watch's: read past it first.
  uint64_t since = 0;
  auto status = co_await read(compositor, options.output, since, nullptr);
  if (status == SystemCallError::kNotFound) {
    fprintf(stderr, "passes: the compositor has not composed onto output %u.\n", *options.output);
  } else if (status != SystemCallError::kSuccess) {
    fprintf(stderr, "passes: the compositor would not give its passes (%ld).\n",
            static_cast<long>(status));
  }
  if ((status != SystemCallError::kSuccess) || !co_await listOutputs(compositor, options.output)) {
    transport.stop();
    executor.stop();
    co_return;
  }
  if (!options.output) {
    printf("Watching the primary output.\n");
  }
  fflush(stdout);

  auto timer = desktop::base::Timer::create();
  std::vector<Pass> all;
  for (unsigned second = 0; second < options.seconds; ++second) {
    std::vector<Pass> part;
    for (long index = 0; index < kReadsPerSecond; ++index) {
      timer.setAfter(std::chrono::microseconds(1'000'000 / kReadsPerSecond));
      (void)co_await desktop::base::Awaitable(executor, timer.handle());
      status = co_await read(compositor, options.output, since, &part);
      if (status != SystemCallError::kSuccess) {
        fprintf(stderr, "passes: the compositor stopped giving its passes (%ld).\n",
                static_cast<long>(status));
        transport.stop();
        executor.stop();
        co_return;
      }
    }
    printf("%3u s: %s\n", second + 1, describe(part).c_str());
    fflush(stdout);
    all.insert(all.end(), part.begin(), part.end());
  }

  printf("All:   %s\n", describe(all).c_str());
  std::vector<double> apart;
  std::vector<double> drawnPixels;
  std::vector<double> recording;
  std::vector<double> gpu;
  std::vector<double> presenting;
  std::vector<double> margins;
  for (size_t index = 0; index < all.size(); ++index) {
    const auto &pass = all[index];
    if (index) {
      apart.push_back(static_cast<double>(pass.began - all[index - 1].began));
    }
    if (!pass.scannedOut) {
      drawnPixels.push_back(static_cast<double>(pass.pixels));
      recording.push_back(pass.composite);
      if (pass.gpu) {
        gpu.push_back(pass.gpu);
      }
    }
    presenting.push_back(pass.present);
    if (pass.margin) {
      margins.push_back(pass.margin);
    }
  }
  printf("Between passes' starts: %s\n", spread(apart).c_str());
  printf("Pixels drawn:           %s\n", spread(drawnPixels, megapixels, "MP").c_str());
  printf("Recording:              %s\n", spread(recording).c_str());
  printf("Drawing on the GPU:     %s\n", spread(gpu).c_str());
  printf("Presenting:             %s\n", spread(presenting).c_str());
  printf("Margin aimed for:       %s\n", spread(margins).c_str());

  result = 0;
  transport.stop();
  executor.stop();
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  Options options;
  auto timed = false;
  for (int index = 1; index < argc; ++index) {
    char *end = nullptr;
    if (!strcmp(argv[index], "-h") || !strcmp(argv[index], "--help")) {
      return usage(0);
    }
    if (!strcmp(argv[index], "-o") && (index + 1 < argc)) {
      auto output = strtoul(argv[++index], &end, 10);
      if (*end || (output > UINT32_MAX)) {
        return usage(1);
      }
      options.output = static_cast<uint32_t>(output);
      continue;
    }
    auto seconds = strtoul(argv[index], &end, 10);
    if (timed || *end || !seconds || (seconds > 3600)) {
      return usage(1);
    }
    options.seconds = static_cast<unsigned>(seconds);
    timed = true;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "passes: no executor.\n");
    return 1;
  }
  int result = 1;
  executor.spawn(watch(executor, options, result));
  executor.run();
  executor.drain();
  return result;
}
