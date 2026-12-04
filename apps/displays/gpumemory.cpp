/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Shows the compositor's GPU memory
 *   Desktop Applications
 **********************************************************/
#include <base/async.h>
#include <base/executor.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <window.capnp.h>
#include <window.rpc.h>

// gpumemory [seconds]: what the compositor holds in GPU memory, once, or once a second for that
// many seconds. See services/windows.md, GPU memory.
namespace {

using desktop::SystemCallError;

int usage(int status) {
  auto *output = status ? stderr : stdout;
  fprintf(output, "usage: gpumemory [seconds]\n");
  fprintf(output, "  Shows what the compositor holds in GPU memory: what Graphite keeps for\n");
  fprintf(output, "  its context and each output, and each output's swapchain and uploads.\n");
  fprintf(output, "  Given 1 to 3600 seconds, shows it once a second for that long.\n");
  return status;
}

// "12.3 MiB" for 12,897,484 bytes.
std::string mebibytes(uint64_t bytes) {
  char text[32];
  snprintf(text, sizeof(text), "%.1f MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  return text;
}

// "30.2 MiB kept, 10.1 MiB of it unused, budget 96.0 MiB".
std::string graphite(::GraphiteMemory::Reader memory) {
  return mebibytes(memory.getKept()) + " kept, " + mebibytes(memory.getUnused()) +
         " of it unused, budget " + mebibytes(memory.getBudget());
}

desktop::base::Async<bool> show(desktop::rpc::Compositor::Client &compositor) {
  auto answer = co_await compositor.memoryRequest().send();
  if (!answer.ok()) {
    fprintf(stderr, "gpumemory: the compositor would not give its memory (%ld).\n",
            static_cast<long>(answer.status()));
    co_return false;
  }
  auto memory = answer.results().getMemory();
  if (!memory.getOnGpu()) {
    printf("The compositor composes on the CPU and holds no GPU memory.\n");
    co_return true;
  }
  printf("Context:          %s\n", graphite(memory.getContext()).c_str());
  printf("Wrapping buffers: %s\n", graphite(memory.getWrapping()).c_str());
  for (auto output : memory.getOutputs()) {
    printf("Output %u: swapchain %s; recorder %s; uploads %s in %u image(s)\n", output.getOutput(),
           mebibytes(output.getSwapchain()).c_str(), graphite(output.getRecorder()).c_str(),
           mebibytes(output.getUploads()).c_str(), output.getUploadCount());
  }
  co_return true;
}

desktop::base::Task watch(desktop::base::Executor &executor, unsigned seconds, int &result) {
  result = 1;
  auto opened = co_await desktop::base::openService(executor, "windows");
  if (!opened.ok()) {
    fprintf(stderr, "gpumemory: the compositor could not be reached (%ld).\n",
            static_cast<long>(opened.status()));
    executor.stop();
    co_return;
  }
  desktop::base::rpc::Client transport(executor, opened.handles.service.take(),
                                       desktop::rpc::Compositor::kInterfaceId);
  desktop::rpc::Compositor::Client compositor(transport);
  transport.start();

  auto okay = co_await show(compositor);
  auto timer = desktop::base::Timer::create();
  for (unsigned second = 1; okay && (second < seconds); ++second) {
    timer.setAfter(std::chrono::seconds(1));
    (void)co_await desktop::base::Awaitable(executor, timer.handle());
    printf("\n");
    okay = co_await show(compositor);
    fflush(stdout);
  }

  result = okay ? 0 : 1;
  transport.stop();
  executor.stop();
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  unsigned seconds = 1;
  if (argc > 2) {
    return usage(1);
  }
  if (argc == 2) {
    if (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) {
      return usage(0);
    }
    char *end = nullptr;
    auto given = strtoul(argv[1], &end, 10);
    if (*end || !given || (given > 3600)) {
      return usage(1);
    }
    seconds = static_cast<unsigned>(given);
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "gpumemory: no executor.\n");
    return 1;
  }
  int result = 1;
  executor.spawn(watch(executor, seconds, result));
  executor.run();
  executor.drain();
  return result;
}
