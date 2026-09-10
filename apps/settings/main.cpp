#include "application.h"
#include <base/process.h>
#include <cstring>

namespace desktop::settings {
namespace {
base::Task stopExecutor(base::Executor &executor) {
  executor.stop();
  co_return;
}
} // namespace
int run(int argc, char **argv) {
  bool smoke = argc == 2 && std::strcmp(argv[1], "--smoke") == 0;
  if (argc != 1 && !smoke) {
    base::logError("Usage: Settings [--smoke]");
    return 1;
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  Application application(executor, smoke);
  executor.spawn(application.start());
  executor.run();
  application.stop();
  executor.spawn(stopExecutor(executor));
  executor.run();
  application.close();
  if (application.work) {
    base::logError("Settings did not drain pending work.");
    return 1;
  }
  return application.result;
}
} // namespace desktop::settings
int main(int argc, char **argv, char **) { return desktop::settings::run(argc, argv); }
