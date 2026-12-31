#pragma once
#include <atomic>
#include <base/async.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <ui/files/browser.h>
#include <ui/files/info_window.h>
#include <ui/files/notice.h>
#include <ui/files/trash.h>
#include <vector>

// Copying, moving, deleting and renaming files, making folders and undoing all of these for a file
// manager, on a thread of its own so a long copy does not hold up the window. See
// library/ui/files.md, Cut, copy, paste and delete, Undo, and New folders and renaming.
namespace desktop::ui::files {

// One thing a request did to the folders it worked on, for undoing it.
struct Step {
  enum class Kind : uint8_t {
    Moved,   // What was at `from` is at `to`.
    Added,   // `to` is new: a copy, or a folder made.
    Trashed, // What was at `from` is at `to`, in the Trash.
    Emptied, // The folder `from` is gone, once what it held had moved.
  };
  Kind kind = Kind::Moved;
  std::string from, to;
  bool operator==(const Step &) const = default;
};

// A file being pasted where something else has its name already: where each is, and what a person
// chooses between them by.
struct Clash {
  struct Side {
    bool folder = false;
    uint64_t size = 0;     // bytes; nothing for a folder
    uint64_t modified = 0; // Unix seconds
  };
  std::string source, target;
  Side pasted, there;
  // Whether the Trash takes what is there if it is replaced.
  bool trashed = false;
};

// What is done about one: the file pasted is given a copy name, takes the place of what is there,
// or is left out.
enum class Choice : uint8_t { KeepBoth, Replace, Skip };
// By where what is there is (Clash::target).
using Choices = std::map<std::string, Choice>;

// Copies, moves, deletes and renames files, makes folders, and undoes what it did, one request
// after another on a thread it starts with the first, and gives each request's result to its
// callback on the executor's thread. Owned by the executor's thread; stop or destroy it before the
// executor drains.
class Export Operations {
public:
  // What a request did: the paths it made, each whole; those it deleted for good, each with
  // everything in it; each step it took, in order, for undo(); what it could not do and why, a
  // sentence each; and whether it was canceled.
  struct Result {
    std::vector<std::string> made;
    std::vector<std::string> gone;
    std::vector<Step> steps;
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

    // For the thread doing it: that it has begun, what there is to do, what was done, what could
    // not be, and what it is about to delete for good.
    void began();
    void counted(uint64_t bytes, uint64_t entries);
    void copied(uint64_t bytes);
    void finishedEntry();
    void failed(std::string why);
    void deleting(const std::string &path) const;

  private:
    friend class Operations;
    std::function<void(const std::string &path)> deleting_;
    mutable std::mutex lock_;
    Progress progress_;
    std::optional<std::chrono::steady_clock::time_point> began_, counted_;
    std::atomic<bool> canceled_{false};
  };

  // `deleting` hears the path of each file about to be deleted for good, with what is kept of it
  // elsewhere to go too, on the thread and before the file goes: from the Trash, from a volume
  // without one, or from the volume it was moved off.
  explicit Operations(base::Executor &executor,
                      std::function<void(const std::string &path)> deleting = {});
  ~Operations();
  Operations(const Operations &) = delete;
  Operations &operator=(const Operations &) = delete;

  // Pastes files into a folder: copies them, or moves them for a cut. A folder whose name a folder
  // there has is merged with it, what is in one going into the other. Any other name already there
  // is dealt with as `choices` says, or, where it says nothing, by giving what is pasted a name
  // with "copy" in it (pasteName), so nothing is replaced that a person was not asked about. What
  // is replaced goes to the Trash where `places` has one, and only once what takes its place has
  // been copied whole. A file cut from the folder it is pasted into stays as it is, one copied into
  // it is given a copy name, and a folder is not pasted into itself or a folder within it. A move
  // between volumes copies and then deletes.
  //
  // What cannot be copied is left out and the rest goes on, except that a volume that is full or
  // read-only ends it. A file or folder moved between volumes is deleted only once everything in it
  // has been copied. Null once stopped, as from remove().
  std::shared_ptr<Job> paste(FileList files, std::string folder, Choices choices,
                             TrashPlaces places, Done done);

  // The names paste() would find taken, for asking about them first: those of the files pasted, and
  // of what is in the folders merged. None for files copied into the folder they are in.
  void clashes(FileList files, std::string folder, TrashPlaces places,
               std::function<void(std::vector<Clash>)> done);

  // Moves files and folders to the Trash of the volume each is on.
  std::shared_ptr<Job> trash(std::vector<std::string> paths, TrashPlaces places, Done done);

  // Which of `paths` no Trash takes, for asking before they are deleted for good. When `undoing`,
  // folders holding nothing are left out, since undo() only removes them.
  void untrashable(std::vector<std::string> paths, TrashPlaces places, bool undoing,
                   std::function<void(std::vector<std::string>)> done);

  // Undoes the steps a request took, the last first, going on past one that cannot be. Nothing is
  // replaced: what would go where something is now stays where it is. What was added goes to the
  // Trash, or is deleted where there is none, but for an empty folder, which is only removed. The
  // steps this takes, given back to it, do what was undone again.
  std::shared_ptr<Job> undo(std::vector<Step> steps, TrashPlaces places, Done done);

  // All there is in the Trash (files::trashed).
  void trashed(TrashPlaces places, std::function<void(std::vector<Trashed>)> done);

  // What is at a path (InfoWindow).
  std::shared_ptr<Job> describe(std::string path, std::function<void(Facts)> done);

  // How much is in `paths`, their files and what is in their folders, giving `told` how much there
  // is so far now and then and all of it once it is done. A folder's volume alone is gone over, as
  // search() goes over it. See library/ui/files.md#info.
  std::shared_ptr<Job> contents(std::vector<std::string> paths, std::function<void(Contents)> told);

  // A file's SHA-256, giving `told` how far it has come likewise.
  std::shared_ptr<Job> digest(std::string path, std::function<void(Digest)> told);

  // How many bytes the files in each of `folders` have, by its path.
  void measure(std::vector<std::string> folders,
               std::function<void(std::map<std::string, uint64_t>)> done);

  // Looks for what a query asks for (Browser::Options::search), giving `found` some of it at a time
  // as it goes and the rest once it is done. The Trash is not among `query.without` unless the
  // caller puts it there; Search does. See library/ui/files.md#searching.
  std::shared_ptr<Job> search(Query query, std::function<void(Found)> found);

  // Deletes files and folders for good, with everything in them, going on past what cannot be
  // deleted.
  std::shared_ptr<Job> remove(std::vector<std::string> paths, Done done);

  // Makes a folder named `name` in `folder`, which `made` then holds. Something there with the
  // name already, ignoring case as volumes compare names, is a failure.
  void makeFolder(std::string folder, std::string name, Done done);

  // Gives what is at `path` another name in the same folder, its new path in `made`. Nothing there
  // with the name already is replaced, which is a failure; changing only the name's case renames
  // it.
  void rename(std::string path, std::string name, Done done);

  // Another name in the same folder for something.
  struct Naming {
    std::string path, name;
  };
  // Gives several things their new names, each new path in `made`, in the order given. One may
  // take a name another of them leaves, so two can exchange theirs, and what is in a folder may be
  // renamed along with it. Otherwise as rename() does each, going on past what cannot be.
  std::shared_ptr<Job> rename(std::vector<Naming> namings, Done done);

  // Whether a request is under way or waiting.
  bool busy() const { return pending_ != 0; }

  // Cancels the request under way, drops those waiting, and waits for the thread. No callback runs
  // after it.
  void stop();
  // Ends as stop() does, but waits without holding up the executor's thread, as a service drawing a
  // dialog for programs must, so that a volume slow to answer stalls nothing else it serves.
  base::Async<bool> finish();

private:
  // Does a request, on the thread, and says in the result what it made and each step it took.
  using Work = std::function<void(Job &job, Result &result)>;
  struct Request {
    std::shared_ptr<Job> job;
    Work work;
    Done done;
  };
  std::shared_ptr<Job> queue(Work work, Done done);
  void run();
  // `told`, for the thread to call while it works: it runs on the executor's thread, unless this
  // has been stopped by then.
  template <typename Said> std::function<void(Said)> telling(std::function<void(Said)> told) {
    auto held = std::make_shared<std::function<void(Said)>>(std::move(told));
    return [this, held, alive = std::weak_ptr<bool>(alive_)](Said said) {
      executor_.post([held, alive, said = std::move(said)]() mutable {
        if (auto living = alive.lock(); living && *living) {
          (*held)(std::move(said));
        }
      });
    };
  }
  // Has the thread end, canceling what it is doing.
  void end();

  base::Executor &executor_;
  std::function<void(const std::string &path)> deleting_;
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
