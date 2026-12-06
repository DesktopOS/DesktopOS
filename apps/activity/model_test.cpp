/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What Activity shows, checked on the build machine
 *   Desktop Applications
 **********************************************************/
#include "model.h"
#include <cmath>
#include <cstdio>

namespace desktop::activity {
namespace {
int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    std::fprintf(stderr, "Failed: %s\n", what);
    ++failures;
  }
}

bool near(float value, float wanted) { return std::fabs(value - wanted) < 0.001f; }

// Two processors, a second apart: the first idle for 250 ms of it and the second for all of it.
Sample first() {
  Sample sample;
  sample.upMicroseconds = 10'000'000;
  sample.processors = {{.number = 0, .idleMicroseconds = 4'000'000, .ipiCalls = 10},
                       {.number = 1, .idleMicroseconds = 9'000'000, .ipiCalls = 20}};
  sample.memory = {.totalPages = 1000, .freePages = 500, .cachedPages = 100, .pageSize = 4096};
  sample.processes = {
      {.id = 0, .name = "kernel", .system = true, .threads = 4, .processorMicroseconds = 1000},
      {.id = 5, .name = "Compositor", .threads = 3, .processorMicroseconds = 2'000'000},
      {.id = 9, .name = "Ending", .state = stats::Lifecycle::kExiting, .threads = 1},
      {.id = 10, .name = "Building", .threads = 2, .processorMicroseconds = 3'000'000},
  };
  sample.threads[5] = {{.id = 6, .processorMicroseconds = 1'000'000},
                       {.id = 7, .processorMicroseconds = 1'000'000}};
  sample.energy = {.available = true,
                   .packageMicrojoules = 50'000'000,
                   .coresMicrojoules = 20'000'000,
                   .memoryMicrojoules = 5'000'000,
                   .cores = {{.processor = 0, .microjoules = 10'000'000}},
                   .upMicroseconds = 10'000'000};
  sample.gpus = {{.name = "gpu/0",
                  .reports = true,
                  .busy = -1,
                  .rings = {{.name = "graphics ring",
                             .work = {{.application = "/Desktop/Apps/Compositor",
                                       .submissions = 10,
                                       .microseconds = 100'000}}},
                            {.name = "video decode ring",
                             .work = {{.application = "/Desktop/Apps/Viewer",
                                       .submissions = 5,
                                       .microseconds = 0}}}},
                  .upMicroseconds = 10'000'000},
                 {.name = "gpu/1", .driver = "driver.virtio-gpu"}};
  power::Battery battery;
  battery.installed = true;
  battery.discharging = true;
  battery.rate = 9300;
  battery.remaining = 30000;
  battery.lastFull = 45000;
  battery.percent = 66;
  sample.power = power::Status{{battery}, true, false};
  return sample;
}

Sample second() {
  auto sample = first();
  sample.upMicroseconds = 11'000'000;
  sample.processors[0].idleMicroseconds += 250'000;
  sample.processors[0].ipiCalls += 30;
  sample.processors[1].idleMicroseconds += 1'000'000;
  sample.processes[1].processorMicroseconds += 500'000;
  sample.processes[3].processorMicroseconds += 1'500'000;
  sample.processes.push_back({.id = 12, .name = "New", .threads = 1});
  sample.threads[5][0].processorMicroseconds += 500'000;
  sample.energy.packageMicrojoules += 6'000'000;
  sample.energy.cores[0].microjoules += 2'000'000;
  *sample.energy.coresMicrojoules += 4'000'000;
  *sample.energy.memoryMicrojoules += 1'000'000;
  sample.energy.upMicroseconds += 2'000'000;
  sample.gpus[0].upMicroseconds += 1'000'000;
  sample.gpus[0].rings[0].work[0].microseconds += 400'000;
  sample.gpus[0].rings[0].work[0].submissions += 60;
  sample.gpus[0].rings[1].work[0].microseconds += 100'000;
  return sample;
}

void processors() {
  Model model;
  model.add(first());
  check(!model.ready(), "one reading gives no shares");
  check(model.busy() == 0, "and no use");
  model.add(second());
  check(model.ready(), "two readings do");
  check(model.processors().size() == 2 && near(model.processors()[0].busy, 0.75f) &&
            near(model.processors()[1].busy, 0),
        "a processor is busy for the interval less its idle time");
  check(near(model.busy(), 0.375f), "and every processor for their sum over all their time");
  check(model.busyHistory().values().size() == 2 &&
            model.processors()[0].history.values().size() == 2,
        "each reading adds to the histories");
  check(near(model.interrupts(), 30), "interrupt calls are counted per second");
}

void processes() {
  Model model;
  model.add(first());
  model.add(second());
  const auto &listed = model.processes();
  check(listed.size() == 4, "the running processes and the kernel are listed, the ending one not");
  const ProcessUse *compositor = nullptr, *building = nullptr, *added = nullptr;
  for (const auto &use : listed) {
    if (use.process.id == 5) {
      compositor = &use;
    } else if (use.process.id == 10) {
      building = &use;
    } else if (use.process.id == 12) {
      added = &use;
    }
  }
  check(compositor && compositor->share && near(*compositor->share, 0.5f),
        "a process's share is its time over one processor's");
  check(building && building->share && near(*building->share, 1.5f),
        "so a process running on several processors at once has more than one's");
  check(added && !added->share, "a process first seen now has no share yet");
  check(model.threadCount() == 10, "the threads of the listed processes are counted");
  const auto *threads = model.threadsOf(5);
  check(threads && threads->size() == 2 && threads->front().share &&
            near(*threads->front().share, 0.5f) && threads->back().share &&
            near(*threads->back().share, 0),
        "a thread's share is figured as its process's is");

  // Counters read a moment apart can overshoot, but never past every processor's time.
  auto overshoot = second();
  overshoot.processes[3].processorMicroseconds += 1'000'000;
  Model again;
  again.add(first());
  again.add(std::move(overshoot));
  for (const auto &use : again.processes()) {
    if (use.process.id == 10) {
      check(use.share && near(*use.share, 2), "a share is kept to the processors there are");
    }
  }
  check(!model.threadsOf(0), "a process not asked about has no threads");
}

void memoryAndPower() {
  Model model;
  model.add(first());
  model.add(second());
  check(near(model.usedHistory().latest(), 0.4f) && near(model.cacheHistory().latest(), 0.1f),
        "memory in use is what is neither free nor cache, and cache is apart from it");
  check(model.packageWatts() && near(*model.packageWatts(), 3) && model.coreWatts().size() == 1 &&
            near(model.coreWatts()[0], 1),
        "watts are the energy used over the counters' own interval");
  const auto &parts = model.partWatts();
  check(parts.cores && near(*parts.cores, 2) && parts.memory && near(*parts.memory, 0.5f) &&
            !parts.graphics && !parts.platform,
        "and so are those of each part the processor counts");
  check(model.batteries().size() == 1 && model.batteries()[0].watts &&
            near(*model.batteries()[0].watts, 9.3f),
        "a battery's rate in milliwatts is its watts");
  check(near(model.batteryHistory().latest(), 9.3f), "and goes on its history");

  power::Battery amps;
  amps.milliwattHours = false;
  amps.rate = 2000;
  amps.voltage = 11'000;
  check(batteryWatts(amps) && near(*batteryWatts(amps), 22), "milliamps convert by the voltage");
  amps.voltage = 0;
  check(!batteryWatts(amps), "and without one do not convert");
  amps.rate = 0;
  amps.voltage = 11'000;
  check(!batteryWatts(amps), "no rate is no reading");
  amps.lastFull = 4000;
  check(wattHours(amps, amps.lastFull) && near(*wattHours(amps, amps.lastFull), 44),
        "a charge in milliamp hours converts to watt-hours by the voltage");
}

void gpus() {
  Model model;
  model.add(first());
  model.add(second());
  const auto &listed = model.gpus();
  check(listed.size() == 2, "every GPU is listed");
  const auto &gpu = listed[0];
  check(gpu.busy && near(*gpu.busy, 0.4f),
        "without a firmware count, the graphics ring's retired work is how busy it was");
  check(gpu.rings.size() == 2 && near(gpu.rings[0].busy, 0.4f) && near(gpu.rings[1].busy, 0.1f),
        "each ring's share is its retired work over the interval");
  check(gpu.programs.size() == 2 && gpu.programs[0].name == "Compositor" &&
            near(gpu.programs[0].share, 0.4f) && gpu.programs[0].submissions == 70 &&
            gpu.programs[1].name == "Viewer",
        "programs are named without their directory, busiest first");
  check(!listed[1].busy && listed[1].rings.empty(), "a GPU that does not report has no use");

  auto counted = second();
  counted.gpus[0].busy = 55;
  Model firmware;
  firmware.add(first());
  firmware.add(counted);
  check(firmware.gpus()[0].busy && near(*firmware.gpus()[0].busy, 0.55f),
        "the firmware's count is taken where it keeps one");
  check(programName("") == "the driver" && programName("Shell") == "Shell",
        "the driver's own work, and a name without a directory");
}

void package() {
  auto before = first();
  before.package = {.available = true, .info = {}, .upMicroseconds = 10'000'000};
  before.package.info.known = kPackageThrottledTime;
  before.package.info.throttledMicroseconds = 1'000'000;
  before.package.info.idleStateCount = 1;
  before.package.info.idleStates[0] = {.state = 2, .microseconds = 3'000'000};
  auto after = second();
  after.package = before.package;
  after.package.upMicroseconds += 2'000'000;
  after.package.info.throttledMicroseconds += 500'000;
  after.package.info.idleStates[0].microseconds += 200'000;
  after.package.info.idleStateCount = 2;
  after.package.info.idleStates[1] = {.state = 10, .microseconds = 1'000'000};

  Model model;
  model.add(before);
  check(!model.packageUse(), "one reading of the package gives no shares");
  model.add(after);
  const auto &use = model.packageUse();
  check(use && use->heldBack && near(*use->heldBack, 0.25f),
        "time held back is a share of the package's own interval");
  check(use && use->idleStates.size() == 2 && near(use->idleStates[0].share, 0.1f) &&
            use->idleStates[1].state == 10 && near(use->idleStates[1].share, 0.5f),
        "and so is each idle state's, one first entered now having no time before");
  model.add(second());
  check(!model.packageUse(), "a reading without the package has no use of it");
}

void sensors() {
  auto reading = [](int64_t drive, int64_t fan) {
    auto sample = first();
    sample.sensors = std::vector<stats::SensorDevice>{
        {.name = "sensors/0", .device = "Drive", .readings = {{.name = "Drive", .value = drive}}},
        {.name = "sensors/1",
         .device = "Board",
         .readings = {{.name = "Fan", .kind = stats::SensorKind::kFan, .value = fan}}}};
    return sample;
  };
  Model model;
  model.add(first());
  check(!model.sensors(), "no sensors until a reading asks for them");
  model.add(reading(40'000, 2000));
  model.add(reading(45'000, 1500));
  model.add(reading(42'000, 1800));
  const auto &listed = model.sensors();
  check(listed && listed->size() == 2 && (*listed)[0].sensors.size() == 1,
        "each device is listed with its sensors");
  const auto &drive = (*listed)[0].sensors[0];
  check(drive.reading.value == 42'000 && drive.lowest == 40'000 && drive.highest == 45'000,
        "a sensor keeps its latest, least and most");
  check((*listed)[1].sensors[0].lowest == 1500 && (*listed)[1].sensors[0].highest == 2000,
        "each device's apart");
  check(drive.history.values().size() == 3 && near(drive.history.latest(), 42),
        "a temperature's history is in degrees");
  model.add(first());
  check(listed && (*listed)[0].sensors[0].history.empty() &&
            (*listed)[0].sensors[0].highest == 45'000,
        "a reading that does not ask ends the history and leaves the rest");
  model.add(reading(41'000, 1800));
  check((*model.sensors())[0].sensors[0].history.values().size() == 1 &&
            (*model.sensors())[0].sensors[0].highest == 45'000,
        "which starts again with the next that does");
}

void histories() {
  History history;
  for (size_t index = 0; index < kHistory + 5; ++index) {
    history.add(static_cast<float>(index));
  }
  check(history.values().size() == kHistory && history.values().front() == 5.0f &&
            history.latest() == static_cast<float>(kHistory + 4),
        "a history keeps the latest kHistory values, oldest first");
  check(history.highest() == static_cast<float>(kHistory + 4), "and knows its highest");
}
} // namespace
} // namespace desktop::activity

int main() {
  using namespace desktop::activity;
  processors();
  processes();
  memoryAndPower();
  package();
  sensors();
  gpus();
  histories();
  std::printf("Activity model: %d failures\n", failures);
  return failures ? 1 : 0;
}
