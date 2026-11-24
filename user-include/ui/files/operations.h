#pragma once
#include <atomic>
#include <base/async.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <ui/files/browser.h>
#include <vector>

// Copying, moving, deleting and renaming files and making folders for a file manager, on a thread
// of its own so a long copy does not hold up the window. See library/ui/files.md, Cut, copy, paste
// and delete, and New folders and renaming.
namespace desktop::ui::files {

// Copies, moves, deletes and renames files, and makes folders, one request after another on a
// thread it starts with the first, and gives each request's result to its callback on the
// executor's thread. Owned by the executor's thread; stop or destroy it before the executor
// drains.
class Export Operations {
public:
  // What a request did: the paths it made, in the order of those it was given, and when it stopped
  // short, why, as the status line says it.
  struct Result {
    std::vector<std::string> made;
    std::string failure;
    bool ok() const { return failure.empty(); }
  };
  using Done = std::function<void(Result)>;

  explicit Operations(base::Executor &executor);
  ~Operations();
  Operations(const Operations &) = delete;
  Operations &operator=(const Operations &) = delete;

  // Pastes files into a folder: copies them, or moves them for a cut. A file that would take the
  // name of one already there is given a name with "copy" in it (pasteName), so nothing is
  // replaced. A file cut from the folder it is pasted into stays as it is, and a folder is not
  // pasted into itself or a folder within it. A move between volumes copies and then deletes.
  void paste(FileList files, std::string folder, Done done);

  // Deletes files and folders, with everything in them.
  void remove(std::vector<std::string> paths, Done done);

  // Makes a folder named `name` in `folder`, which `made` then holds. Something there with the
  // name already, ignoring case as volumes compare names, is a failure.
  void makeFolder(std::string folder, std::string name, Done done);

  // Gives what is at `path` another name in the same folder, its new path in `made`. Nothing there
  // with the name already is replaced, which is a failure; changing only the name's case renames
  // it.
  void rename(std::string path, std::string name, Done done);

  // Whether a request is under way or waiting.
  bool busy() const { return pending_ != 0; }

  // Ends the request under way between one file and the next, drops those waiting, and waits for
  // the thread. No callback runs after it.
  void stop();
  // Ends as stop() does, but waits for the file under way without holding up the executor's
  // thread, as a service drawing a dialog for programs must, so that the copy of a large file
  // stalls nothing else it serves.
  base::Async<bool> finish();

private:
  struct Request {
    std::function<Result(const std::atomic<bool> &stopping)> work;
    Done done;
  };
  void queue(Request request);
  void run();

  base::Executor &executor_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  unsigned pending_ = 0;
  // Set on the executor's thread once the thread has ended, which finish() waits for; the thread
  // tells it only while this exists.
  bool ended_ = false;
  base::Waiters ending_;
  std::shared_ptr<bool> exists_ = std::make_shared<bool>(true);

  // Shared with the thread.
  std::mutex lock_;
  std::condition_variable waiting_;
  std::deque<Request> requests_;
  std::atomic<bool> stopping_{false};
  std::thread thread_;
};
} // namespace desktop::ui::files
