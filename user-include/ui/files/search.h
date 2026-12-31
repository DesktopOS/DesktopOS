#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <ui/files/browser.h>
#include <ui/files/operations.h>
#include <vector>

namespace desktop::ui {
class WindowHost;
}

// Finding what a browser seeks below the folder it shows, on a thread of its own so the window is
// never held up: what the Files application and the file dialogs share. See
// library/ui/files.md#searching.
namespace desktop::ui::files {

// Answers a browser's Options::search. Owned by the executor's thread; stop it before the host
// drains.
class Export Search {
public:
  // `host` shows `browser`, and both outlive this. Neither is used before look().
  Search(base::Executor &executor, WindowHost &host, Browser &browser)
      : executor_(executor), host_(host), browser_(browser), operations_(executor) {}
  Search(const Search &) = delete;
  Search &operator=(const Search &) = delete;

  // As Browser::Options::search has it: gives what `query` finds to the browser and has the host
  // draw it. The Trash of each volume is passed over.
  void look(std::optional<Query> query, uint64_t request);

  bool busy() const { return operations_.busy(); }
  // Ends the search and waits for its thread, as Operations::stop does, or without holding up the
  // executor's thread, as Operations::finish does.
  void stop();
  base::Async<bool> finish();

private:
  base::Async<bool> begin(Query query, uint64_t request);

  base::Executor &executor_;
  WindowHost &host_;
  Browser &browser_;
  Operations operations_;
  bool running_ = true;
  // The request being answered, or none, and what is being done for it.
  uint64_t request_ = 0;
  std::vector<std::shared_ptr<Operations::Job>> jobs_;
};
} // namespace desktop::ui::files
