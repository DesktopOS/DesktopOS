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
  if (argc == 2 && std::strncmp(argv[1], "--frames=", 9) == 0) {
    char *end = nullptr;
    auto value = std::strtoul(argv[1] + 9, &end, 10);
    if (!value || value > 1000000 || *end) {
      base::logError("--frames must be between 1 and 1000000.");
      return 1;
    }
    frames = static_cast<uint32_t>(value);
  } else if (argc != 1) {
    base::logError("Usage: ui-demo [--frames=N]");
    return 1;
  }
  base::Executor executor;
  Application application(executor, frames);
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
