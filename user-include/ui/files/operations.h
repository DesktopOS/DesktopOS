#pragma once
#include <atomic>
#include <base/async.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <ui/files/browser.h>
#include <ui/files/notice.h>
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
  // What a request did: the paths it made, each whole; what it could not do and why, a sentence
  // each; and whether it was canceled.
  struct Result {
    std::vector<std::string> made;
    Failures failures;
    bool canceled = false;
    bool ok() const { return failures.empty() && !canceled; }
  };
  using Done = std::function<void(Result)>;

  // A request under way or waiting, for its owner to follow and cancel. Any thread may call it.
  class Export Job {
  public:
    // How far it has come, and what has failed so far.
    Progress progress() const;

    // Ends it before the next megabyte of the file being copied, or the next file. What it has
    // finished stays, and a file copied in part is removed. Its result still comes back.
    void cancel() { canceled_ = true; }
    bool canceled() const { return canceled_; }

    // For the thread doing it: that it has begun, what there is to do, what was done, and what
    // could not be.
    void began();
    void counted(uint64_t bytes, uint64_t entries);
    void copied(uint64_t bytes);
    void finishedEntry();
    void failed(std::string why);

  private:
    mutable std::mutex lock_;
    Progress progress_;
    std::optional<std::chrono::steady_clock::time_point> began_, counted_;
    std::atomic<bool> canceled_{false};
  };

  explicit Operations(base::Executor &executor);
  ~Operations();
  Operations(const Operations &) = delete;
  Operations &operator=(const Operations &) = delete;

  // Pastes files into a folder: copies them, or moves them for a cut. A file that would take the
  // name of one already there is given a name with "copy" in it (pasteName), so nothing is
  // replaced. A file cut from the folder it is pasted into stays as it is, and a folder is not
  // pasted into itself or a folder within it. A move between volumes copies and then deletes.
  //
  // What cannot be copied is left out and the rest goes on, except that a volume that is full or
  // read-only ends it. A file or folder moved between volumes is deleted only once everything in it
  // has been copied. Null once stopped, as from remove().
  std::shared_ptr<Job> paste(FileList files, std::string folder, Done done);

  // Deletes files and folders, with everything in them, going on past what cannot be deleted.
  std::shared_ptr<Job> remove(std::vector<std::string> paths, Done done);

  // Makes a folder named `name` in `folder`, which `made` then holds. Something there with the
  // name already, ignoring case as volumes compare names, is a failure.
  void makeFolder(std::string folder, std::string name, Done done);

  // Gives what is at `path` another name in the same folder, its new path in `made`. Nothing there
  // with the name already is replaced, which is a failure; changing only the name's case renames
  // it.
  void rename(std::string path, std::string name, Done done);

  // Whether a request is under way or waiting.
  bool busy() const { return pending_ != 0; }

  // Cancels the request under way, drops those waiting, and waits for the thread. No callback runs
  // after it.
  void stop();
  // Ends as stop() does, but waits without holding up the executor's thread, as a service drawing a
  // dialog for programs must, so that a volume slow to answer stalls nothing else it serves.
  base::Async<bool> finish();

private:
  // Does a request, on the thread, and gives the paths it made.
  using Work = std::function<std::vector<std::string>(Job &job)>;
  struct Request {
    std::shared_ptr<Job> job;
    Work work;
    Done done;
  };
  std::shared_ptr<Job> queue(Work work, Done done);
  void run();
  // Has the thread end, canceling what it is doing.
  void end();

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
  std::shared_ptr<Job> underWay_;
  bool stopping_ = false; // Written on the executor's thread alone.
  std::thread thread_;
};
} // namespace desktop::ui::files
