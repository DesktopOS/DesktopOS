#include "application.h"
#include "comparison.h"
#include <base/log.h>
#include <base/process.h>
#include <cstdlib>
#include <cstring>

namespace desktop::demo {
namespace {
base::Task stopExecutor(base::Executor &executor) {
  executor.stop();
  co_return;
}
} // namespace

int run(int argc, char **argv) {
  uint32_t frames = 0;
  bool skia = false, paths = false, compare = false;
  for (int i = 1; i < argc; ++i) {
    if (std::strncmp(argv[i], "--frames=", 9) == 0) {
      char *end = nullptr;
      auto value = std::strtoul(argv[i] + 9, &end, 10);
      if (!value || value > 1000000 || *end) {
        base::logError("--frames must be between 1 and 1000000.");
        return 1;
      }
      frames = static_cast<uint32_t>(value);
    } else if (std::strcmp(argv[i], "--renderer=skia") == 0) {
      skia = true;
    } else if (std::strcmp(argv[i], "--renderer=native") == 0) {
      skia = false;
    } else if (std::strcmp(argv[i], "--scene=paths") == 0) {
      paths = true;
    } else if (std::strcmp(argv[i], "--compare") == 0) {
      compare = true;
    } else {
      base::logError(
          "Usage: ui-demo [--renderer=native|skia] [--scene=paths] [--frames=N] [--compare]");
      return 1;
    }
  }
  if (paths && !skia) {
    base::logError("The paths scene requires --renderer=skia.");
    return 1;
  }
  if (compare) {
    auto font = font::Font::open("NotoSans-Regular");
    if (!font) {
      return 1;
    }
    auto clock = [] {
      uint64_t seconds = 0, nanos = 0;
      base::check(base::clockGet(kSystemCallClockMonotonic, &seconds, &nanos));
      return seconds * 1000000 + nanos / 1000;
    };
    return compareCPU(font->bytes(), clock, [](const char *line) { base::logInfo("%s", line); })
               ? 0
               : 1;
  }
  base::Executor executor;
  Application application(executor, frames, skia, paths);
  if (!application.executor.valid()) {
    return 1;
  }
  application.executor.spawn(application.start());
  application.executor.run();
  application.stop();
  application.executor.spawn(stopExecutor(application.executor));
  application.executor.run();
  application.close();
  return application.result;
}
} // namespace desktop::demo

int main(int argc, char **argv, char **) { return desktop::demo::run(argc, argv); }
