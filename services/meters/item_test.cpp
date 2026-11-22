/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The bar's meters, checked on the build machine
 *   Desktop Meters
 **********************************************************/
#include "item.h"
#include <cstdio>

namespace desktop::meters {
namespace {
int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    std::fprintf(stderr, "Failed: %s\n", what);
    ++failures;
  }
}

// A reading of two processors, a second after the last at `up`, the first busy for `busy` of it.
activity::Sample reading(uint64_t up, uint64_t idle, bool gpu) {
  activity::Sample sample;
  sample.upMicroseconds = up;
  sample.processors = {{.number = 0, .idleMicroseconds = idle},
                       {.number = 1, .idleMicroseconds = up}};
  sample.memory = {.totalPages = 1000, .freePages = 500, .cachedPages = 100, .pageSize = 4096};
  if (gpu) {
    sample.gpus = {{.name = "gpu/0",
                    .reports = true,
                    .graphicsClock = 400,
                    .busy = 30,
                    .rings = {{.name = "video decode ring"}},
                    .upMicroseconds = up}};
  } else {
    sample.gpus = {{.name = "gpu/0", .driver = "driver.virtio-gpu"}};
  }
  return sample;
}

const bar::Entry *entry(const bar::State &state, const std::string &identifier) {
  for (const auto &menu : state.menus) {
    for (const auto &each : menu.entries) {
      if (each.identifier == identifier) {
        return &each;
      }
    }
  }
  return nullptr;
}

void meters() {
  activity::Model model;
  check(!stateOf(Meter::Processor, false, model).shown, "a meter its setting hides is absent");
  auto before = stateOf(Meter::Processor, true, model);
  check(before.shown && before.icon.graphed && before.icon.history.empty() &&
            before.tooltip == "Processors",
        "a meter shown before its readings keeps its graph's room, with nothing in it");

  // Thirty readings, each with the first processor busy for half the second since the last.
  for (uint64_t second = 1; second <= 30; ++second) {
    model.add(reading(second * 1'000'000, second * 500'000, true));
  }
  auto processor = stateOf(Meter::Processor, true, model);
  check(processor.icon.picture == bar::Picture::Processor &&
            processor.icon.history.size() == kGraphed,
        "the processors' meter graphs its last 24 readings");
  check(processor.icon.history.back() == 0.25f, "each of every processor's time in use");
  check(processor.tooltip == "Processors: 25% in use", "its tooltip says how busy they are");
  check(processor.popup == bar::Popup::Menus && entry(processor, "use") &&
            entry(processor, "use")->detail == "25%" && !entry(processor, "use")->enabled,
        "its menu says so too, as a row that does nothing");
  check(entry(processor, kOpen) && entry(processor, kOpen)->enabled && entry(processor, kHide),
        "and ends with Open Activity and Hide from the Bar");

  auto memory = stateOf(Meter::Memory, true, model);
  check(memory.icon.picture == bar::Picture::Memory && memory.icon.history.back() == 0.4f,
        "the memory meter graphs what is in use, besides the cache");
  check(entry(memory, "use") && entry(memory, "use")->detail == "1.6 MB of 3.9 MB",
        "and its menu what is in use of the total");
  check(!entry(memory, "pressure"), "it says nothing of pressure while it is normal");

  auto gpu = stateOf(Meter::Gpu, true, model);
  check(gpu.shown && gpu.icon.picture == bar::Picture::Gpu && gpu.icon.history.back() == 0.3f,
        "the GPU meter graphs its firmware's count");
  check(entry(gpu, "ring-0") && entry(gpu, "ring-0")->label == "Video decode ring",
        "and lists its rings");

  activity::Model silent;
  silent.add(reading(1'000'000, 0, false));
  silent.add(reading(2'000'000, 0, false));
  check(!stateOf(Meter::Gpu, true, silent).shown, "with no GPU reporting, the GPU meter is absent");
  check(serviceOf(Meter::Memory) == "bar.memory" && std::string(keyOf(Meter::Gpu)) == "gpu",
        "each meter is named by its key");
  check(wholePercent(0.004f) == "0%" && wholePercent(1) == "100%", "percentages are whole");
}
} // namespace
} // namespace desktop::meters

int main() {
  desktop::meters::meters();
  std::printf("Meters: %d failures\n", desktop::meters::failures);
  return desktop::meters::failures ? 1 : 0;
}
