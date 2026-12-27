/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Rendering what the machine says, checked
 *   Desktop Statistics Utilities
 **********************************************************/
#include "text.h"

#include <cstdio>
#include <set>
#include <string>
#include <vector>

// What the statistics utilities decide before they print anything, exercised on the build machine.
//
// None of it reaches a service or makes a system call, so none of it needs a machine to boot. This
// is the arrangement services/vfs/naming_test.cpp already uses for mount point naming.
namespace {

using namespace desktop::stats;

int failures = 0;

void check(const char *what, const std::string &got, const std::string &wanted) {
  if (got != wanted) {
    printf("%s: expected \"%s\", got \"%s\"\n", what, wanted.c_str(), got.c_str());
    ++failures;
  }
}

void check(const char *what, bool got, bool wanted) {
  if (got != wanted) {
    printf("%s: expected %s\n", what, wanted ? "true" : "false");
    ++failures;
  }
}

Snapshot sample() {
  Snapshot from;
  from.memory = {
      .totalPages = 1000,
      .freePages = 400,
      .cachedPages = 100,
      .dirtyPages = 25,
      .kernelPages = 50,
      .kernelHeapPages = 30,
      .kernelHeapBytesInUse = 100000,
      .kernelStackPages = 12,
      .kernelTablePages = 6,
      .kernelDevicePages = 2,
      .reservedPages = 40,
      .pageSize = 4096,
      .faultReclaims = 7,
      .compressedPages = 60,
      .storePages = 8,
      .decompressions = 21,
      .lazyPages = 30,
      .pressure = Pressure::kWarning,
  };
  from.upMicroseconds = 10000000;
  from.processors = {
      {.number = 0,
       .idleMicroseconds = 4000000,
       .runningProcessId = 3,
       .idle = false,
       .performanceState = 1,
       .performanceStateMicroseconds = {5000000, 1000000}},
      {.number = 1,
       .idleMicroseconds = 10000000,
       .runningProcessId = 0,
       .idle = true,
       .idleStateEntries = {40, 7},
       .idleStateMicroseconds = {0, 9000000},
       .hardwareRequest = 0xc0003201,
       .levels = {{.processor = 1,
                   .highest = 48,
                   .guaranteed = 17,
                   .highestChanged = true,
                   .guaranteedChanged = false}},
       .referenceMegahertz = 2496,
       .activeCycles = 3000000,
       .referenceCycles = 2000000,
       .coreKind = desktop::SystemCoreKind::kLittle,
       .capacity = 34},
  };
  from.mounts = {
      {.target = "/Desktop",
       .source = "volume/0",
       .format = "desktopfs",
       .service = "filesystem.desktopfs",
       .device = 2,
       .readOnly = true,
       .label = "DesktopOS",
       .identifier = "desktopfs:0001"},
      {.target = "/Volumes/Data",
       .source = "volume/1",
       .format = "desktopfs",
       .service = "filesystem.desktopfs",
       .device = 3,
       .readOnly = false,
       .label = "Data",
       .identifier = "desktopfs:0002"},
  };
  from.network = {
      .interfaces = {{.name = "ethernet/0",
                      .receivedFrames = 12,
                      .receivedBytes = 3400,
                      .receiveDrops = 1,
                      .sentFrames = 9,
                      .sentBytes = 2100,
                      .sendDrops = 0}},
      .protocols = {{.name = "tcp", .sent = 5, .received = 7, .dropped = 2, .errors = 1},
                    {.name = "udp", .sent = 3, .received = 4}},
  };
  from.energy = {.available = true,
                 .packageMicrojoules = 52000000,
                 .coresMicrojoules = 16000000,
                 .platformMicrojoules = 180000000,
                 .cores = {{.processor = 0, .microjoules = 9000000},
                           {.processor = 2, .microjoules = 7000000}}};
  from.package = {
      .available = true,
      .info = {.known = desktop::kPackageTemperature | desktop::kPackageLimitReasons,
               .celsius = 34,
               .limitCelsius = 100,
               .limitedBy = 0,
               .wasLimitedBy = desktop::kLimitedByTemperature | desktop::kLimitedByBurstPower,
               .sustained = {.milliwatts = 15000, .windowMilliseconds = 32000},
               .idleStateCount = 1,
               .idleStates = {{.state = 10, .microseconds = 12000000}}}};
  from.sensors = {{.name = "sensors/0",
                   .driver = "acpi",
                   .device = "Board",
                   .readings = {{.name = "Ambient",
                                 .kind = SensorKind::kTemperature,
                                 .value = 31500,
                                 .text = {},
                                 .high = 60000,
                                 .critical = {}},
                                {.name = "Limited by",
                                 .kind = SensorKind::kState,
                                 .value = 0,
                                 .text = "temperature",
                                 .high = {},
                                 .critical = {}}}}};
  from.gpus = {
      {.name = "gpu/0",
       .driver = "driver.amdgpu",
       .device = "Radeon Vega 8",
       .reports = true,
       .graphicsClock = 400,
       .fabricClock = 1200,
       .busy = 12,
       .graphicsOn = true,
       .rings = {{.name = "graphics ring",
                  .pending = 2,
                  .idleMicroseconds = 0,
                  .work = {{.application = "Compositor", .submissions = 30, .microseconds = 4000},
                           {.application = "", .submissions = 2, .microseconds = 100}}}},
       .upMicroseconds = 9000000},
      {.name = "gpu/1", .driver = "driver.virtio-gpu", .device = "virtio-gpu"},
  };
  from.devices = {
      {.name = "block/0",
       .deviceClass = "block",
       .firmwareName = "pci00:02.0",
       .identifiers = {"pci:1af4:1001", "pci-class:01:00:00"},
       .driver = "driver.virtio-block",
       .registerAddress = 0xc000,
       .registerSize = 0x1000,
       .interruptNumber = 11,
       .hasInterrupt = true},
      {.name = "keyboard/0",
       .deviceClass = "keyboard",
       .firmwareName = "pci00:05.0",
       .identifiers = {"pci:1af4:1052"},
       .driver = "driver.virtio-keyboard"},
  };
  from.allocator = {
      .pageSize = 4096,
      .regions = {{.base = 0x100000,
                   .pages = 1000,
                   .freePages = 6,
                   .reservedPages = 4,
                   // Two single pages and one block of four, which is six.
                   .freeBlocks = {2, 0, 1, 0}}},
      .pool = {.pages = 500, .freePages = 3, .freeBlocks = {3, 0}},
      .magazinePages = 12,
  };
  from.processes = {
      {.id = 0, .name = "Kernel", .system = true, .threads = 2, .processorMicroseconds = 500000},
      {.id = 3,
       .parentId = 1,
       .name = "Vfs",
       .state = Lifecycle::kRunning,
       .priority = 4,
       .threads = 1,
       .processorMicroseconds = 1500000,
       .createdMicroseconds = 2000000,
       .residentPages = 200,
       .privatePages = 120,
       .tablePages = 8},
  };

  return from;
}

void checkBytes() {
  check("zero bytes", text::formatBytes(0), "0 B");
  check("a byte", text::formatBytes(1), "1 B");

  // Right up to the boundary and over it, which is where a unit change is either right or off by
  // one in a way nothing else would show.
  check("just under a kilobyte", text::formatBytes(1023), "1023 B");
  check("a kilobyte", text::formatBytes(1024), "1.0 KB");
  check("one and a half kilobytes", text::formatBytes(1536), "1.5 KB");
  check("a megabyte", text::formatBytes(1024 * 1024), "1.0 MB");

  // Above a hundred of a unit the tenth is dropped, because the third digit of a memory figure is
  // noise.
  check("a hundred megabytes", text::formatBytes(100ull * 1024 * 1024), "100 MB");
  check("ninety-nine megabytes", text::formatBytes(99ull * 1024 * 1024), "99.0 MB");
  check("a gigabyte", text::formatBytes(1024ull * 1024 * 1024), "1.0 GB");
  check("a terabyte", text::formatBytes(1024ull * 1024 * 1024 * 1024), "1.0 TB");

  // Rounding that carries into the next unit has to move the unit with it rather than print 1024.
  check("all but a hair of a megabyte", text::formatBytes((1024 * 1024) - 1), "1.0 MB");
}

void checkDuration() {
  check("nothing at all", text::formatDuration(0), "0.00s");
  check("a hundredth", text::formatDuration(10000), "0.01s");
  check("a second and a quarter", text::formatDuration(1250000), "1.25s");
  check("just under a minute", text::formatDuration(59990000), "59.99s");
  check("a minute", text::formatDuration(60000000), "1:00");
  check("four minutes five seconds", text::formatDuration(245000000), "4:05");
  check("an hour", text::formatDuration(3600000000ull), "1:00:00");
  check("an hour four minutes five", text::formatDuration(3845000000ull), "1:04:05");
  check("a day", text::formatDuration(86400000000ull), "1d 0:00:00");
  check("two days and change", text::formatDuration(183845000000ull), "2d 3:04:05");
}

void checkPercent() {
  check("nothing of nothing", text::formatPercent(0, 0), "0.0%");
  check("nothing of something", text::formatPercent(0, 100), "0.0%");
  check("half", text::formatPercent(50, 100), "50.0%");
  check("all of it", text::formatPercent(100, 100), "100.0%");
  check("a third", text::formatPercent(1, 3), "33.3%");

  // Two counters read a moment apart can cross, and a utilisation above a hundred per cent is a
  // report about arithmetic rather than about the machine.
  check("more than all of it", text::formatPercent(120, 100), "100.0%");
}

void checkShare() {
  // Process usage and individual CPU usage share a denominator: one processor's elapsed time.
  check("half a processor", text::formatShare(0, 500000, 1000000), "50.0%");
  check("one full processor", text::formatShare(0, 1000000, 1000000), "100.0%");
  check("two full processors", text::formatShare(0, 2000000, 1000000), "200.0%");
  check("several threads", text::formatShare(100000, 2350000, 1000000), "225.0%");
  check("matches a CPU", text::formatShare(100000, 850000, 1000000),
        text::formatPercent(750000, 1000000));

  // Counters are matched by process identity. Approximate in-flight corrections can still make a
  // later sample smaller, which must not wrap into a huge percentage.
  check("nothing happened", text::formatShare(1000, 1000, 1000000), "0.0%");
  check("time ran backwards", text::formatShare(2000, 1000, 1000000), "0.0%");

  check("no time passed", text::formatShare(0, 1000, 0), "0.0%");
}

// What ps -o writes, in the forms POSIX gives, which scripts parse.
void checkPosix() {
  check("no processor time", text::formatPosixTime(0), "00:00:00");
  check("seconds are truncated", text::formatPosixTime(1990000), "00:00:01");
  check("an hour four minutes five", text::formatPosixTime(3845000000ull), "01:04:05");
  check("days of processor time", text::formatPosixTime(183845000000ull), "2-03:04:05");

  check("just created", text::formatPosixElapsed(0), "00:00");
  check("minutes without hours", text::formatPosixElapsed(245000000), "04:05");
  check("hours once there are some", text::formatPosixElapsed(3845000000ull), "01:04:05");
  check("days since creation", text::formatPosixElapsed(183845000000ull), "2-03:04:05");

  check("no life yet", text::formatPosixShare(1000, 0), "0.0");
  check("a quarter of a processor", text::formatPosixShare(250000, 1000000), "25.0");
  check("past one processor", text::formatPosixShare(3000000, 2000000), "150.0");
}

void checkSummary() {
  auto from = sample();
  auto summary = text::summarise(from.memory);

  check("total", std::to_string(summary.totalBytes), std::to_string(1000ull * 4096));
  check("free", std::to_string(summary.freeBytes), std::to_string(400ull * 4096));
  check("cached", std::to_string(summary.cachedBytes), std::to_string(100ull * 4096));
  check("dirty", std::to_string(summary.dirtyBytes), std::to_string(25ull * 4096));
  check("lazy", std::to_string(summary.lazyBytes), std::to_string(30ull * 4096));

  // Neither the cache nor lazily freed memory is counted as used, since the machine can reclaim
  // both on demand.
  check("used", std::to_string(summary.usedBytes), std::to_string(470ull * 4096));

  // A cache larger than the machine cannot happen, but a reader that wrapped rather than clamped
  // would report eighteen exabytes rather than zero if it did.
  Memory crossed = {.totalPages = 10, .freePages = 8, .cachedPages = 8, .pageSize = 4096};
  check("more spare than there is", std::to_string(text::summarise(crossed).usedBytes), "0");

  // Compressed memory is reported at its uncompressed size, and the store at what it costs. The
  // store is already inside used, since its pages come from the allocator, so reporting it changes
  // no total.
  check("compressed", std::to_string(summary.compressedBytes), std::to_string(60ull * 4096));
  check("store", std::to_string(summary.storeBytes), std::to_string(8ull * 4096));
  check("naming the store moved nothing", std::to_string(summary.usedBytes),
        std::to_string(470ull * 4096));

  // The kernel's parts add up to its total, and the heap's allocated bytes are not counted again.
  check("kernel parts add up",
        std::to_string(summary.heapBytes + summary.stackBytes + summary.tableBytes +
                       summary.deviceBytes),
        std::to_string(summary.kernelBytes));
  check("heap in use", std::to_string(summary.heapInUseBytes), "100000");
  check("reserved", std::to_string(summary.reservedBytes), std::to_string(40ull * 4096));
}

void checkNames() {
  auto from = sample();
  std::string value;

  check("a plain name resolves", text::namedValue(from, "memory.free", value), true);
  check("and reads the right thing", value, std::to_string(400ull * 4096));

  check("the uptime", text::namedValue(from, "machine.uptime", value), true);
  check("uptime value", value, "10000000");

  check("an enumeration reads as its word", text::namedValue(from, "memory.pressure", value), true);
  check("pressure value", value, "warning");

  check("what is held compressed", text::namedValue(from, "memory.compressed", value), true);
  check("compressed value", value, std::to_string(60ull * 4096));
  check("what holds it", text::namedValue(from, "memory.store", value), true);
  check("store value", value, std::to_string(8ull * 4096));
  check("expansions since boot", text::namedValue(from, "memory.decompressions", value), true);
  check("decompressions value", value, "21");

  // A name that is both a value and the start of others reads as the value.
  check("the kernel", text::namedValue(from, "memory.kernel", value), true);
  check("kernel value", value, std::to_string(50ull * 4096));
  check("its heap", text::namedValue(from, "memory.kernel.heap", value), true);
  check("heap value", value, std::to_string(30ull * 4096));
  check("allocated from it", text::namedValue(from, "memory.kernel.heap.used", value), true);
  check("allocated value", value, "100000");

  check("an indexed name", text::namedValue(from, "cpu.1.idle", value), true);
  check("indexed value", value, "10000000");

  // Busy is the uptime less the idle time, so a processor that has been idle throughout is busy
  // for none of it.
  check("a derived indexed name", text::namedValue(from, "cpu.1.busy", value), true);
  check("derived value", value, "0");
  check("the other processor", text::namedValue(from, "cpu.0.busy", value), true);
  check("its busy time", value, "6000000");

  // Idle states appear only as far as the processor used them.
  check("a deep idle state", text::namedValue(from, "cpu.1.state1.time", value), true);
  check("its time", value, "9000000");
  check("an idle state never used", text::namedValue(from, "cpu.1.state2.entries", value), false);
  check("idle states on a processor without any",
        text::namedValue(from, "cpu.0.state0.entries", value), false);
  check("a performance state", text::namedValue(from, "cpu.0.pstate", value), true);
  check("its index", value, "1");
  check("time at a performance state", text::namedValue(from, "cpu.0.pstate1.time", value), true);
  check("that time", value, "1000000");
  check("performance states on a processor without any",
        text::namedValue(from, "cpu.1.pstate", value), false);
  check("an HWP request's minimum", text::namedValue(from, "cpu.1.hwp.minimum", value), true);
  check("its value", value, "1");
  check("an HWP request's maximum", text::namedValue(from, "cpu.1.hwp.maximum", value), true);
  check("its value", value, "50");
  check("an HWP request's preference", text::namedValue(from, "cpu.1.hwp.preference", value), true);
  check("its value", value, "192");
  check("the level it reaches now", text::namedValue(from, "cpu.1.hwp.highest", value), true);
  check("its value", value, "48");
  check("whether that moved", text::namedValue(from, "cpu.1.hwp.highest.changed", value), true);
  check("that it did", value, "1");
  check("the level it sustains", text::namedValue(from, "cpu.1.hwp.guaranteed", value), true);
  check("its value", value, "17");
  check("whether that moved", text::namedValue(from, "cpu.1.hwp.guaranteed.changed", value), true);
  check("that it did not", value, "0");
  check("no levels where the processor has none",
        text::namedValue(from, "cpu.0.hwp.highest", value), false);
  check("no HWP request where the processor has none",
        text::namedValue(from, "cpu.0.hwp.minimum", value), false);
  check("a hybrid processor's kind", text::namedValue(from, "cpu.1.kind", value), true);
  check("its value", value, "little");
  check("its capacity", text::namedValue(from, "cpu.1.capacity", value), true);
  check("its value", value, "34");
  check("no kind where the machine has one", text::namedValue(from, "cpu.0.kind", value), false);
  check("active cycles", text::namedValue(from, "cpu.1.cycles.active", value), true);
  check("their count", value, "3000000");
  check("no cycles without the counters", text::namedValue(from, "cpu.0.cycles.active", value),
        false);

  // Average frequency while busy: 2496 MHz times 1.5.
  auto later = from.processors[1];
  later.activeCycles += 3000000;
  later.referenceCycles += 2000000;
  check("the frequency between two readings",
        text::busyMegahertz(from.processors[1], later) == std::optional<uint32_t>(3744), true);
  check("no frequency without the counters",
        text::busyMegahertz(from.processors[0], from.processors[0]).has_value(), false);

  check("the package's energy", text::namedValue(from, "energy.package", value), true);
  check("its microjoules", value, "52000000");
  check("a core's first processor", text::namedValue(from, "energy.core.1.processor", value), true);
  check("its number", value, "2");
  check("a core's energy", text::namedValue(from, "energy.core.1.total", value), true);
  check("its total", value, "7000000");
  check("a core past the end", text::namedValue(from, "energy.core.2.total", value), false);
  check("the cores together", text::namedValue(from, "energy.cores", value), true);
  check("their microjoules", value, "16000000");
  check("the platform's energy", text::namedValue(from, "energy.platform", value), true);
  check("its microjoules", value, "180000000");
  check("a domain the processor does not count", text::namedValue(from, "energy.graphics", value),
        false);

  check("the package's temperature", text::namedValue(from, "package.temperature", value), true);
  check("its value", value, "34");
  check("what has limited it", text::namedValue(from, "package.limited.ever", value), true);
  check("their names", value, "temperature, burst power");
  check("a limit's window", text::namedValue(from, "package.power.sustained.window", value), true);
  check("in milliseconds", value, "32000");
  check("a limit that is off", text::namedValue(from, "package.power.burst", value), false);
  check("time throttled it does not count", text::namedValue(from, "package.throttled", value),
        false);
  check("an idle state", text::namedValue(from, "package.idle.c10", value), true);
  check("its time", value, "12000000");
  check("a sensor", text::namedValue(from, "sensors.0.reading.0.value", value), true);
  check("in its unit", value, "31500");
  check("where it warns", text::namedValue(from, "sensors.0.reading.0.high", value), true);
  check("no critical limit", text::namedValue(from, "sensors.0.reading.0.critical", value), false);
  check("a state", text::namedValue(from, "sensors.0.reading.1.value", value), true);
  check("in words", value, "temperature");

  // Without energy counters there are no names, rather than zeros that would look measured.
  auto without = from;
  without.energy = {};
  check("no energy counters", text::namedValue(without, "energy.package", value), false);

  check("a GPU's name", text::namedValue(from, "gpu.0.name", value), true);
  check("its device name", value, "gpu/0");
  check("a GPU's busy percent", text::namedValue(from, "gpu.0.busy", value), true);
  check("that percent", value, "12");
  check("a ring's time", text::namedValue(from, "gpu.0.ring.0.time", value), true);
  check("summed over its programs", value, "4100");
  check("a ring's submissions", text::namedValue(from, "gpu.0.ring.0.submissions", value), true);
  check("also summed", value, "32");
  check("a program's time", text::namedValue(from, "gpu.0.ring.0.program.0.time", value), true);
  check("that program's", value, "4000");
  check("a program's name", text::namedValue(from, "gpu.0.ring.0.program.0.name", value), true);
  check("as the driver names it", value, "Compositor");
  // A GPU whose driver reports nothing has its names, and no figures that would look measured.
  check("an unreporting GPU's driver", text::namedValue(from, "gpu.1.driver", value), true);
  check("its service", value, "driver.virtio-gpu");
  check("an unreporting GPU's clock", text::namedValue(from, "gpu.1.clock.graphics", value), false);
  check("a GPU past the end", text::namedValue(from, "gpu.2.name", value), false);
  check("a GPU needs the GPUs", text::wantedFor("gpu.0.busy").gpus, true);
  check("a GPU needs no processes", text::wantedFor("gpu.0.busy").processes, false);
  check("memory wants no GPUs", text::wantedFor("memory.free").gpus, false);

  check("a process name", text::namedValue(from, "process.1.name", value), true);
  check("process name value", value, "Vfs");
  check("pages become bytes", text::namedValue(from, "process.1.resident", value), true);
  check("resident value", value, std::to_string(200ull * 4096));
  check("a creation time", text::namedValue(from, "process.1.created", value), true);
  check("in microseconds", value, "2000000");

  // What does not resolve. A name nothing answers to, an index past the end of the list, a group
  // that exists with a leaf that does not, and a prefix on its own.
  check("an unknown name", text::namedValue(from, "memory.nonsense", value), false);
  check("an unknown group", text::namedValue(from, "nonsense.free", value), false);
  check("a processor past the end", text::namedValue(from, "cpu.9.idle", value), false);
  check("a process past the end", text::namedValue(from, "process.9.name", value), false);
  check("an unknown leaf", text::namedValue(from, "cpu.0.nonsense", value), false);
  check("a group on its own", text::namedValue(from, "memory", value), false);
  check("a null name", text::namedValue(from, nullptr, value), false);

  // A name that is a prefix of a real one must not resolve as it, in either direction.
  check("a truncated name", text::namedValue(from, "memory.fre", value), false);
  check("an extended name", text::namedValue(from, "memory.frees", value), false);
}

void checkEnumeration() {
  auto from = sample();

  std::vector<std::string> names;
  std::set<std::string> seen;
  text::eachNamedValue(from, "", [&](const std::string &name, const std::string &) {
    names.push_back(name);
    seen.insert(name);
  });

  check("something was enumerated", !names.empty(), true);

  // No two entries share a name; a duplicate would make one of them unreachable, and nothing else
  // would catch that.
  check("every name is distinct", seen.size() == names.size(), true);

  // Every enumerated name resolves on its own, so the two lookup paths agree.
  for (const auto &name : names) {
    std::string value;
    if (!text::namedValue(from, name.c_str(), value)) {
      printf("enumerated \"%s\" does not resolve\n", name.c_str());
      ++failures;
    }
  }

  // A prefix reaches its own subtree and nothing else, matching whole components.
  size_t underMemory = 0;
  text::eachNamedValue(from, "memory", [&](const std::string &name, const std::string &) {
    ++underMemory;
    if (name.compare(0, 7, "memory.") != 0) {
      printf("\"%s\" is not under memory\n", name.c_str());
      ++failures;
    }
  });
  check("the memory subtree has entries", underMemory > 0, true);
  check("and is smaller than everything", underMemory < names.size(), true);

  size_t underProcessor = 0;
  text::eachNamedValue(from, "cpu",
                       [&](const std::string &, const std::string &) { ++underProcessor; });
  // Five names each. Processor 0's performance states add its current state and a time for each of
  // two; processor 1's two idle states add two more each, its kind and capacity two, its HWP
  // request three, its performance levels four and its cycle counts three.
  check("both processors are enumerated", underProcessor == 2 * 5 + 3 + 2 * 2 + 2 + 3 + 4 + 3,
        true);

  // "process" must not match "processors", a component under "machine": a substring match would get
  // this wrong.
  size_t underProcess = 0;
  text::eachNamedValue(from, "process", [&](const std::string &name, const std::string &) {
    ++underProcess;
    if (name.compare(0, 8, "process.") != 0) {
      printf("\"%s\" is not under process\n", name.c_str());
      ++failures;
    }
  });
  // Seventeen names each, and process.count.
  check("both processes are enumerated", underProcess == (2 * 17) + 1, true);

  size_t underMount = 0;
  text::eachNamedValue(from, "mount", [&](const std::string &name, const std::string &) {
    ++underMount;
    if (name.compare(0, 6, "mount.") != 0) {
      printf("\"%s\" is not under mount\n", name.c_str());
      ++failures;
    }
  });
  check("both mounts are enumerated", underMount == (2 * 8) + 1, true);
}

void checkDevicesAndAllocator() {
  auto from = sample();
  std::string value;

  check("a device name", text::namedValue(from, "device.0.name", value), true);
  check("device name value", value, "block/0");
  check("a device driver", text::namedValue(from, "device.0.driver", value), true);
  check("driver value", value, "driver.virtio-block");

  // Identifiers are joined rather than indexed, because a device has a handful and a name per one
  // would be a name whose count varies by device.
  check("device identifiers", text::namedValue(from, "device.0.identifiers", value), true);
  check("identifier value", value, "pci:1af4:1001 pci-class:01:00:00");

  // A device with no interrupt says so rather than reporting line zero, which is a real line.
  check("an interrupt", text::namedValue(from, "device.0.interrupt", value), true);
  check("interrupt value", value, "11");
  check("no interrupt", text::namedValue(from, "device.1.interrupt", value), true);
  check("absent interrupt value", value, "-");

  check("a device past the end", text::namedValue(from, "device.9.name", value), false);

  // The allocator invariant, through the naming: two single pages and a block of four is six
  // pages, and the region says six.
  check("region free", text::namedValue(from, "allocator.region.0.free", value), true);
  check("region free value", value, std::to_string(6ull * 4096));

  // The largest order that still has a block is the one number that says whether a large
  // allocation would succeed.
  check("the largest block", text::namedValue(from, "allocator.region.0.largest", value), true);
  check("largest value", value, "2");

  check("region blocks", text::namedValue(from, "allocator.region.0.blocks", value), true);
  check("blocks value", value, "2 0 1 0");

  check("the pool", text::namedValue(from, "allocator.pool.free", value), true);
  check("pool value", value, std::to_string(3ull * 4096));

  // What the magazines hold, which is why the regions and the memory figure disagree.
  check("the magazines", text::namedValue(from, "allocator.magazine", value), true);
  check("magazine value", value, std::to_string(12ull * 4096));

  check("a region past the end", text::namedValue(from, "allocator.region.9.free", value), false);
}

void checkMounts() {
  auto from = sample();
  std::string value;

  check("a mount target", text::namedValue(from, "mount.0.target", value), true);
  check("target value", value, "/Desktop");
  check("a mount format", text::namedValue(from, "mount.1.format", value), true);
  check("format value", value, "desktopfs");

  // A boolean reads as a digit rather than a word, because this is what a script tests.
  check("a read-only mount", text::namedValue(from, "mount.0.readonly", value), true);
  check("read-only value", value, "1");
  check("a writable mount", text::namedValue(from, "mount.1.readonly", value), true);
  check("writable value", value, "0");

  check("a mount past the end", text::namedValue(from, "mount.9.target", value), false);
  check("the mount count", text::namedValue(from, "mount.count", value), true);
  check("mount count value", value, "2");
}

void checkNetwork() {
  auto from = sample();
  std::string value;

  check("an interface name", text::namedValue(from, "net.interface.0.name", value), true);
  check("interface name value", value, "ethernet/0");
  check("received bytes", text::namedValue(from, "net.interface.0.received.bytes", value), true);
  check("received bytes value", value, "3400");
  check("an interface past the end", text::namedValue(from, "net.interface.1.name", value), false);
  check("the interface count", text::namedValue(from, "net.interface.count", value), true);
  check("interface count value", value, "1");

  // Protocols by name, not position.
  check("TCP errors", text::namedValue(from, "net.tcp.errors", value), true);
  check("TCP errors value", value, "1");
  check("UDP received", text::namedValue(from, "net.udp.received", value), true);
  check("UDP received value", value, "4");
  check("an unknown protocol", text::namedValue(from, "net.sctp.sent", value), false);

  size_t listed = 0;
  text::eachNamedValue(from, "net.tcp",
                       [&](const std::string &, const std::string &) { ++listed; });
  check("TCP's names", listed == 5, true);

  check("a guest needs the guests", text::wantedFor("guest.0.paused").guests, true);
  check("memory wants no guests", text::wantedFor("memory.free").guests, false);
  check("a counter needs the network", text::wantedFor("net.tcp.sent").network, true);
  check("a counter needs no processes", text::wantedFor("net.tcp.sent").processes, false);
  check("memory wants no network", text::wantedFor("memory.free").network, false);
  check("no name wants the network", text::wantedFor("").network, true);
}

void checkWanted() {
  // Reading one value should not cost a process list.
  check("memory needs memory", text::wantedFor("memory.free").memory, true);
  check("memory needs no processes", text::wantedFor("memory.free").processes, false);
  check("a process needs the list", text::wantedFor("process.0.name").processes, true);
  // Its memory figures are in pages, and the page size comes with the memory statistics.
  check("a process needs the page size", text::wantedFor("process.0.owned").memory, true);
  check("a processor needs processors", text::wantedFor("cpu.0.idle").processors, true);

  // Reading the levels wakes every processor, so only for a name that can show them.
  check("a processor needs its levels", text::wantedFor("cpu.0.hwp.highest").performanceLevels,
        true);
  check("the machine needs no levels", text::wantedFor("machine.uptime").performanceLevels, false);

  // The uptime comes back with the processors, so asking about the machine is asking about them.
  check("the machine needs processors", text::wantedFor("machine.uptime").processors, true);

  // Everything, for a caller that named nothing.
  check("no name wants memory", text::wantedFor("").memory, true);
  check("no name wants processes", text::wantedFor("").processes, true);

  check("a device needs the device list", text::wantedFor("device.0.name").devices, true);
  check("a device needs no processes", text::wantedFor("device.0.name").processes, false);
  check("the allocator needs the allocator", text::wantedFor("allocator.pool.free").allocator,
        true);
  check("the allocator needs no devices", text::wantedFor("allocator.pool.free").devices, false);

  check("a mount needs the table", text::wantedFor("mount.0.target").mounts, true);
  check("a mount needs no processes", text::wantedFor("mount.0.target").processes, false);

  // Every field of Wanted defaults to true, so a reader that named only some of them would ask for
  // everything without saying so. This is what catches that.
  check("memory wants no mounts", text::wantedFor("memory.free").mounts, false);
  check("memory wants no devices", text::wantedFor("memory.free").devices, false);
  check("memory wants no allocator", text::wantedFor("memory.free").allocator, false);
  check("no name wants mounts", text::wantedFor("").mounts, true);
  check("no name wants devices", text::wantedFor("").devices, true);

  // And nothing, for a name nothing answers to.
  check("an unknown group wants nothing", text::wantedFor("nonsense.thing").processes, false);
  check("an unknown group wants no mounts", text::wantedFor("nonsense.thing").mounts, false);
}
} // namespace

int main() {
  checkBytes();
  checkDuration();
  checkPercent();
  checkShare();
  checkPosix();
  checkSummary();
  checkNames();
  checkMounts();
  checkDevicesAndAllocator();
  checkEnumeration();
  checkWanted();
  checkNetwork();

  return failures;
}
