#include "application.h"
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
  bool paths = false;
  for (int i = 1; i < argc; ++i) {
    if (std::strncmp(argv[i], "--frames=", 9) == 0) {
      char *end = nullptr;
      auto value = std::strtoul(argv[i] + 9, &end, 10);
      if (!value || value > 1000000 || *end) {
        base::logError("--frames must be between 1 and 1000000.");
        return 1;
      }
      frames = static_cast<uint32_t>(value);
    } else if (std::strcmp(argv[i], "--scene=paths") == 0) {
      paths = true;
    } else {
      base::logError("Usage: ui-demo [--scene=paths] [--frames=N]");
      return 1;
    }
  }
  base::Executor executor;
  Application application(executor, frames, paths);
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
