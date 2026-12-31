#pragma once
#include <base/executor.h>
#include <cstdint>
#include <desktop/export.h>
#include <memory>
#include <string>
#include <ui/files/info_window.h>
#include <ui/files/operations.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
}

namespace desktop::ui::files {

// Finds out what an info window says, on a thread of its own so the window is never held up.
// Answers InfoWindow::Options. Owned by the executor's thread; stop it before the host drains. See
// library/ui/files.md#info.
class Export Examiner {
public:
  // `host` shows `window`, and both outlive this. Neither is used before look() or digest().
  Examiner(base::Executor &executor, WindowHost &host, InfoWindow &window)
      : host_(host), window_(window), operations_(executor) {}
  Examiner(const Examiner &) = delete;
  Examiner &operator=(const Examiner &) = delete;

  void look(std::vector<std::string> paths, uint64_t request);
  void digest(std::string path, uint64_t request);
  // Ends what was asked for, for another question to follow.
  void cancel();

  bool busy() const { return operations_.busy(); }
  // Ends it for good, as Operations::stop does.
  void stop() { operations_.stop(); }

private:
  WindowHost &host_;
  InfoWindow &window_;
  Operations operations_;
  std::vector<std::shared_ptr<Operations::Job>> jobs_;
};
} // namespace desktop::ui::files
