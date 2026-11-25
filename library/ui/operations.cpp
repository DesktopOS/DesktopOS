#include <fcntl.h>
#include <filesystem/name.h>
#include <filesystem>
#include <sys/exchange.h>
#include <sys/stat.h>
#include <system_error>
#include <ui/files/operations.h>
#include <unistd.h>
#include <utility>

// Copying, moving, deleting and renaming files and making folders on a thread of their own. See
// library/ui/files.md, Cut, copy, paste and delete, and New folders and renaming.
namespace desktop::ui::files {
namespace {
namespace fs = std::filesystem;

std::string failed(std::string_view doing, std::string_view path, const std::error_code &error) {
  auto name = leaf(path);
  return "Could not " + std::string(doing) + " " + (name.empty() ? std::string(path) : name) +
         ": " + error.message() + ".";
}

// Copies a file's bytes and permissions to `to`, which must not exist: a clone, sharing its blocks,
// where both are on one volume that clones (services/files.md#clones), and otherwise a copy.
bool copyFile(const fs::path &from, const fs::path &to, std::error_code &error) {
  auto source = ::open(from.c_str(), O_RDONLY | O_CLOEXEC);
  if (source < 0) {
    error = std::error_code(errno, std::generic_category());
    return false;
  }
  struct stat described = {};
  auto target =
      (::fstat(source, &described) == 0)
          ? ::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, described.st_mode & 07777)
          : -1;
  if (target < 0) {
    error = std::error_code(errno, std::generic_category());
    ::close(source);
    return false;
  }
  auto cloned = ::fclone(target, source) == 0;
  ::close(target);
  ::close(source);
  if (cloned) {
    return true;
  }

  // Copied instead, over the empty file the clone was to fill.
  return fs::copy_file(from, to, fs::copy_options::overwrite_existing, error);
}

// Copies a file, a link or a folder with everything in it, keeping modified times. Stops between
// one file and the next once `stopping` is set, which counts as having failed.
bool copyTree(const fs::path &from, const fs::path &to, const std::atomic<bool> &stopping,
              std::error_code &error) {
  if (stopping) {
    error = std::make_error_code(std::errc::operation_canceled);
    return false;
  }
  auto status = fs::symlink_status(from, error);
  if (error) {
    return false;
  }
  if (fs::is_symlink(status)) {
    fs::copy_symlink(from, to, error);
    return !error;
  }
  if (fs::is_directory(status)) {
    if (!fs::create_directory(to, error) && !error) {
      error = std::make_error_code(std::errc::file_exists);
    }
    if (error) {
      return false;
    }
    for (fs::directory_iterator next(from, error), end; !error && next != end;
         next.increment(error)) {
      if (!copyTree(next->path(), to / next->path().filename(), stopping, error)) {
        return false;
      }
    }
    if (error) {
      return false;
    }
  } else if (!copyFile(from, to, error)) {
    return false;
  }
  // The time is kept where the volume can keep it, and a volume that cannot is no failure.
  std::error_code ignored;
  if (auto time = fs::last_write_time(from, ignored); !ignored) {
    fs::last_write_time(to, time, ignored);
  }
  return true;
}

// A name in `folder` nothing has: `name` itself, or the first of its copy names that is free.
std::string freeName(const std::string &folder, const std::string &name, bool isFolder) {
  for (unsigned attempt = 0;; ++attempt) {
    auto path = join(folder, pasteName(name, isFolder, attempt));
    std::error_code error;
    if (!fs::exists(fs::symlink_status(path, error))) {
      return path;
    }
  }
}

Operations::Result pasteFiles(const FileList &files, const std::string &folder,
                              const std::atomic<bool> &stopping) {
  Operations::Result result;
  for (const auto &source : files.paths) {
    if (stopping) {
      break;
    }
    if (files.cut && within(parent(source), folder) && within(folder, parent(source))) {
      continue;
    }
    if (within(folder, source)) {
      result.failure = leaf(source) + " cannot be pasted into itself.";
      break;
    }
    std::error_code error;
    auto status = fs::symlink_status(source, error);
    if (error) {
      result.failure = failed(files.cut ? "move" : "copy", source, error);
      break;
    }
    auto target = freeName(folder, leaf(source), fs::is_directory(status));
    if (files.cut) {
      fs::rename(source, target, error);
      // Between volumes a move is a copy and a delete.
      if (error == std::errc::cross_device_link) {
        error.clear();
        if (copyTree(source, target, stopping, error)) {
          fs::remove_all(source, error);
        }
      }
    } else {
      copyTree(source, target, stopping, error);
    }
    if (error) {
      result.failure = failed(files.cut ? "move" : "copy", source, error);
      break;
    }
    result.made.push_back(std::move(target));
  }
  return result;
}

// What a failure to name something `name` says when something there already has the name.
std::string taken(std::string_view name) {
  return "Something named " + std::string(name) + " is already there.";
}

Operations::Result makeFolder(const std::string &folder, const std::string &name) {
  Operations::Result result;
  auto path = join(folder, name);
  std::error_code error;
  if (!fs::create_directory(path, error) && !error) {
    error = std::make_error_code(std::errc::file_exists);
  }
  if (error) {
    result.failure = error == std::errc::file_exists ? taken(name) : failed("make", path, error);
    return result;
  }
  result.made.push_back(std::move(path));
  return result;
}

Operations::Result renameFile(const std::string &path, const std::string &name) {
  Operations::Result result;
  auto target = join(parent(path), name);
  std::error_code error;
  // The entry itself, its name's case changed, is renamed; anything else with the name, which
  // volumes compare ignoring case, is left alone rather than replaced.
  if (!filesystem::sameName(leaf(path), name) && fs::exists(fs::symlink_status(target, error))) {
    result.failure = taken(name);
    return result;
  }
  error.clear();
  if (filesystem::sameName(leaf(path), name)) {
    // Volumes take a name spelled with other capitals as the same name, which they refuse to
    // rename an entry to, so the capitals change through a name nothing else has.
    std::string between;
    for (unsigned attempt = 0; between.empty() || fs::exists(fs::symlink_status(between, error));
         ++attempt) {
      between = join(parent(path), "." + name + ".renaming" + std::to_string(attempt));
    }
    error.clear();
    fs::rename(path, between, error);
    if (!error) {
      fs::rename(between, target, error);
      if (error) {
        std::error_code back;
        fs::rename(between, path, back);
      }
    }
  } else {
    fs::rename(path, target, error);
  }
  if (error) {
    result.failure = failed("rename", path, error);
    return result;
  }
  result.made.push_back(std::move(target));
  return result;
}

Operations::Result removeFiles(const std::vector<std::string> &paths,
                               const std::atomic<bool> &stopping) {
  Operations::Result result;
  for (const auto &path : paths) {
    if (stopping) {
      break;
    }
    std::error_code error;
    fs::remove_all(path, error);
    if (error) {
      result.failure = failed("delete", path, error);
      break;
    }
  }
  return result;
}
} // namespace

Operations::Operations(base::Executor &executor) : executor_(executor), ending_(executor) {}

Operations::~Operations() { stop(); }

void Operations::paste(FileList files, std::string folder, Done done) {
  queue({[files = std::move(files), folder = std::move(folder)](const std::atomic<bool> &stopping) {
           return pasteFiles(files, folder, stopping);
         },
         std::move(done)});
}

void Operations::makeFolder(std::string folder, std::string name, Done done) {
  queue({[folder = std::move(folder), name = std::move(name)](const std::atomic<bool> &) {
           return files::makeFolder(folder, name);
         },
         std::move(done)});
}

void Operations::rename(std::string path, std::string name, Done done) {
  queue({[path = std::move(path), name = std::move(name)](const std::atomic<bool> &) {
           return renameFile(path, name);
         },
         std::move(done)});
}

void Operations::remove(std::vector<std::string> paths, Done done) {
  queue({[paths = std::move(paths)](const std::atomic<bool> &stopping) {
           return removeFiles(paths, stopping);
         },
         std::move(done)});
}

void Operations::queue(Request request) {
  if (stopping_) {
    return;
  }
  ++pending_;
  {
    std::lock_guard held(lock_);
    requests_.push_back(std::move(request));
  }
  waiting_.notify_one();
  if (!thread_.joinable()) {
    thread_ = std::thread([this] { run(); });
  }
}

void Operations::run() {
  for (;;) {
    Request request;
    {
      std::unique_lock held(lock_);
      waiting_.wait(held, [this] { return stopping_ || !requests_.empty(); });
      if (stopping_) {
        executor_.post([this, exists = std::weak_ptr<bool>(exists_)] {
          if (exists.lock()) {
            ended_ = true;
            ending_.notify();
          }
        });
        return;
      }
      request = std::move(requests_.front());
      requests_.pop_front();
    }
    auto result = request.work(stopping_);
    // The result goes back to the executor's thread, unless this has been stopped by then.
    executor_.post([this, alive = std::weak_ptr<bool>(alive_), done = std::move(request.done),
                    result = std::move(result)]() mutable {
      if (auto living = alive.lock(); !living || !*living) {
        return;
      }
      --pending_;
      if (done) {
        done(std::move(result));
      }
    });
  }
}

void Operations::stop() {
  *alive_ = false;
  {
    std::lock_guard held(lock_);
    stopping_ = true;
    requests_.clear();
  }
  waiting_.notify_all();
  if (thread_.joinable()) {
    thread_.join();
  }
  pending_ = 0;
}

base::Async<bool> Operations::finish() {
  *alive_ = false;
  {
    std::lock_guard held(lock_);
    stopping_ = true;
    requests_.clear();
  }
  waiting_.notify_all();
  if (thread_.joinable()) {
    while (!ended_) {
      co_await ending_;
    }
    thread_.join();
  }
  pending_ = 0;
  co_return true;
}
} // namespace desktop::ui::files
