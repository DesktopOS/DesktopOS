#include <algorithm>
#include <cerrno>
#include <chrono>
#include <dirent.h>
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

// A megabyte at a time, so a copy can say how far it has come and be canceled within a large file.
constexpr size_t kPiece = 1024 * 1024;

// How much the file system is asked to copy at a time, where it copies: as much as an SMB server
// takes in one request. The progress shown moves, and canceling takes effect, between these.
constexpr size_t kCopiedAtOnce = 16 * 1024 * 1024;

// How much of a file is copied before it is written back, between these and as much as the volume
// takes in about the time below: so how far a copy has come is how much has reached the volume
// rather than memory, and canceling never waits for long.
constexpr size_t kLeastWritten = 4 * kPiece, kMostWritten = 64 * kPiece;
constexpr auto kWriting = std::chrono::milliseconds(250);

std::error_code lastError() { return {errno, std::generic_category()}; }
std::error_code canceled() { return std::make_error_code(std::errc::operation_canceled); }

// Why something failed, to follow what did.
std::string reason(const std::error_code &error) {
  switch (error.value()) {
  case ENOENT:
    return "it is not there";
  case EACCES:
  case EPERM:
    return "permission denied";
  case EEXIST:
    return "the name is taken";
  case ENOSPC:
    return "the volume is full";
  case EROFS:
    return "the volume is read-only";
  case EFBIG:
    return "it is too large for the volume";
  case ENAMETOOLONG:
    return "the name is too long";
  case EILSEQ:
    return "the volume does not allow the name";
  case EIO:
    return "the volume could not be read or written";
  default: {
    // Without the name of the error's number, which the C library ends its message with.
    auto message = error.message();
    return message.substr(0, message.find(" (E"));
  }
  }
}

// A file descriptor, closed with it.
class Descriptor {
public:
  explicit Descriptor(int number) : number_(number) {}
  Descriptor(const Descriptor &) = delete;
  Descriptor &operator=(const Descriptor &) = delete;
  ~Descriptor() { close(); }
  bool valid() const { return number_ >= 0; }
  int number() const { return number_; }
  // Whether what was written through it could be written back.
  bool close() { return !valid() || ::close(std::exchange(number_, -1)) == 0; }

private:
  int number_;
};

// One request as the thread does it: what it says of how it goes, through its job, and whether it
// goes on.
class Doing {
public:
  // `what` is what a failure says could not be done: "copy".
  Doing(Operations::Job &job, std::string_view what) : job_(job), what_(what) {}

  // Whether to do nothing more: it was canceled, or a volume takes nothing more.
  bool over() const { return refused_ || job_.canceled(); }

  // The file or folder it has come to, which failures name what is within it from.
  void come(const std::string &path) { within_ = parent(path); }

  // Says that `path` could not be done, unless it was canceled. Always false.
  bool failed(const fs::path &path, const std::error_code &error, std::string_view what = {}) {
    refused_ = refused_ || error == std::errc::no_space_on_device ||
               error == std::errc::read_only_file_system;
    return error == std::errc::operation_canceled ? false : failed(path, reason(error), what);
  }
  bool failed(const fs::path &path, const std::string &why, std::string_view what = {}) {
    auto full = path.string();
    auto name = full.substr(full.starts_with(within_) ? within_.size() : 0);
    name.erase(0, name.starts_with('/') ? 1 : 0);
    job_.failed("Could not " + std::string(what.empty() ? what_ : what) + " " + name + ": " + why +
                ".");
    return false;
  }

  // Says that an entry was deleted, which only a request to delete counts: one moved was counted as
  // it was copied.
  void deleted() {
    if (what_ == "delete") {
      job_.finishedEntry();
    }
  }

  Operations::Job &job() { return job_; }
  std::vector<char> &buffer() {
    buffer_.resize(kPiece);
    return buffer_;
  }

  // Writes back what was written to a file once there is enough of it. `unwritten` is how much.
  std::error_code writeBack(int file, size_t &unwritten) {
    if (unwritten < writtenEvery_) {
      return {};
    }
    unwritten = 0;
    auto start = std::chrono::steady_clock::now();
    if (::fdatasync(file) != 0) {
      return lastError();
    }
    auto took = std::chrono::steady_clock::now() - start;
    if (took > kWriting) {
      writtenEvery_ = std::max(writtenEvery_ / 2, kLeastWritten);
    } else if (took < kWriting / 2) {
      writtenEvery_ = std::min(writtenEvery_ * 2, kMostWritten);
    }
    return {};
  }

private:
  Operations::Job &job_;
  std::string_view what_;
  std::string within_;
  std::vector<char> buffer_;
  size_t writtenEvery_ = 2 * kLeastWritten;
  bool refused_ = false;
};

// Counts files, folders and links, with everything in the folders, and with `sizes` the bytes in
// the files. What cannot be read is left for doing it to come to.
void count(const std::vector<std::string> &paths, bool sizes, Doing &doing) {
  uint64_t bytes = 0, entries = 0;
  auto add = [&](auto &&self, const fs::directory_entry &entry) -> void {
    if (doing.over()) {
      return;
    }
    ++entries;
    std::error_code error;
    auto status = entry.symlink_status(error);
    if (fs::is_directory(status)) {
      for (fs::directory_iterator next(entry.path(), error), end; !error && next != end;
           next.increment(error)) {
        self(self, *next);
      }
    } else if (sizes && fs::is_regular_file(status)) {
      auto size = entry.file_size(error);
      bytes += error ? 0 : size;
    }
  };
  for (const auto &path : paths) {
    std::error_code error;
    add(add, fs::directory_entry(path, error));
  }
  doing.job().counted(bytes, entries);
}

// Copies what one open file has left to another.
std::error_code copyBytes(int from, int to, Doing &doing) {
  auto &buffer = doing.buffer();
  size_t unwritten = 0;
  for (;;) {
    if (doing.over()) {
      return canceled();
    }
    auto count = ::read(from, buffer.data(), buffer.size());
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      return count < 0 ? lastError() : std::error_code();
    }
    for (ssize_t at = 0; at < count;) {
      auto put = ::write(to, buffer.data() + at, static_cast<size_t>(count - at));
      if (put < 0 && errno != EINTR) {
        return lastError();
      }
      at += std::max<ssize_t>(put, 0);
    }
    unwritten += static_cast<size_t>(count);
    if (auto error = doing.writeBack(to, unwritten); error) {
      return error;
    }
    doing.job().copied(static_cast<uint64_t>(count));
  }
}

// Copies what one open file has left to another by asking the file system to, as a share's server
// can (services/files.md#copying-within-a-file-system), and reads and writes it where that cannot.
std::error_code copyRest(int from, int to, Doing &doing) {
  for (;;) {
    if (doing.over()) {
      return canceled();
    }
    auto count = ::copy_file_range(from, nullptr, to, nullptr, kCopiedAtOnce, 0);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count < 0 && (errno == EOPNOTSUPP || errno == EXDEV || errno == EINVAL)) {
      return copyBytes(from, to, doing);
    }
    if (count <= 0) {
      return count < 0 ? lastError() : std::error_code();
    }
    doing.job().copied(static_cast<uint64_t>(count));
  }
}

// Copies a file's bytes and permissions to `to`, which must not exist: a clone, sharing its blocks,
// where both are on one volume that clones (services/files.md#clones), and otherwise a copy. Leaves
// nothing there if it fails.
std::error_code copyFile(const fs::path &from, const fs::path &to, Doing &doing) {
  Descriptor source(::open(from.c_str(), O_RDONLY | O_CLOEXEC));
  struct stat described = {};
  if (!source.valid() || ::fstat(source.number(), &described) != 0) {
    return lastError();
  }
  Descriptor target(
      ::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, described.st_mode & 07777));
  if (!target.valid()) {
    return lastError();
  }
  std::error_code error;
  if (::fclone(target.number(), source.number()) == 0) {
    doing.job().copied(static_cast<uint64_t>(described.st_size));
  } else {
    error = copyRest(source.number(), target.number(), doing);
  }
  if (!target.close() && !error) {
    error = lastError();
  }
  if (error) {
    ::unlink(to.c_str());
  }
  return error;
}

// Copies a file, a link or a folder with everything in it, keeping modified times, and goes on past
// what cannot be copied. Whether everything was.
bool copyTree(const fs::path &from, const fs::path &to, Doing &doing) {
  if (doing.over()) {
    return false;
  }
  std::error_code error;
  auto status = fs::symlink_status(from, error);
  if (error) {
    return doing.failed(from, error);
  }
  bool whole = true;
  if (fs::is_symlink(status)) {
    fs::copy_symlink(from, to, error);
    if (error) {
      return error == std::errc::operation_not_permitted
                 ? doing.failed(from, "the volume does not hold links")
                 : doing.failed(from, error);
    }
    doing.job().finishedEntry();
    return true;
  }
  if (fs::is_directory(status)) {
    if (!fs::create_directory(to, error) && !error) {
      error = std::make_error_code(std::errc::file_exists);
    }
    if (error) {
      return doing.failed(from, error);
    }
    for (fs::directory_iterator next(from, error), end; !error && next != end;
         next.increment(error)) {
      whole = copyTree(next->path(), to / next->path().filename(), doing) && whole;
      if (doing.over()) {
        return false;
      }
    }
    if (error) {
      whole = doing.failed(from, error);
    }
  } else if (error = copyFile(from, to, doing); error) {
    return doing.failed(from, error);
  }
  // The time is kept where the volume can keep it, and a volume that cannot is no failure.
  std::error_code ignored;
  if (auto time = fs::last_write_time(from, ignored); !ignored) {
    fs::last_write_time(to, time, ignored);
  }
  doing.job().finishedEntry();
  return whole;
}

// Deletes what `name` names in the folder `in` has open, or with AT_FDCWD by its path, with
// everything in it, going on past what cannot be deleted. Whether everything was. A folder is
// emptied through its own descriptor, opened without following a link, so one exchanged for a link
// meanwhile leads to nothing else. `path` is where it is, for failures.
bool removeTree(int in, const char *name, const fs::path &path, Doing &doing) {
  if (doing.over()) {
    return false;
  }
  auto folder = ::openat(in, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (folder < 0 && errno != ENOTDIR && errno != ELOOP) {
    return errno == ENOENT || doing.failed(path, lastError(), "delete");
  }
  if (folder >= 0) {
    auto *listing = ::fdopendir(folder);
    if (!listing) {
      auto error = lastError();
      ::close(folder);
      return doing.failed(path, error, "delete");
    }
    // Listed whole first, since deleting what a listing has yet to reach may upset it.
    std::vector<std::string> names;
    while (const auto *entry = ::readdir(listing)) {
      if (std::string_view found = entry->d_name; found != "." && found != "..") {
        names.emplace_back(found);
      }
    }
    bool emptied = true;
    for (const auto &found : names) {
      emptied = removeTree(folder, found.c_str(), path / found, doing) && emptied;
    }
    ::closedir(listing);
    if (!emptied) {
      return false;
    }
  }
  if (::unlinkat(in, name, folder >= 0 ? AT_REMOVEDIR : 0) != 0 && errno != ENOENT) {
    return doing.failed(path, lastError(), "delete");
  }
  doing.deleted();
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

std::vector<std::string> pasteFiles(const FileList &files, const std::string &folder,
                                    Operations::Job &job) {
  Doing doing(job, files.cut ? "move" : "copy");
  std::vector<std::string> made, copying;
  for (const auto &source : files.paths) {
    if (doing.over()) {
      return made;
    }
    if (files.cut && within(parent(source), folder) && within(folder, parent(source))) {
      continue;
    }
    if (within(folder, source)) {
      job.failed(leaf(source) + " cannot be pasted into itself.");
      continue;
    }
    if (!files.cut) {
      copying.push_back(source);
      continue;
    }
    doing.come(source);
    std::error_code error;
    auto status = fs::symlink_status(source, error);
    if (error) {
      doing.failed(source, error);
      continue;
    }
    auto target = freeName(folder, leaf(source), fs::is_directory(status));
    fs::rename(source, target, error);
    // Between volumes a move is a copy and a delete.
    if (error == std::errc::cross_device_link) {
      copying.push_back(source);
    } else if (error) {
      doing.failed(source, error);
    } else {
      made.push_back(std::move(target));
    }
  }

  if (copying.empty()) {
    return made;
  }
  count(copying, true, doing);
  for (const auto &source : copying) {
    if (doing.over()) {
      break;
    }
    doing.come(source);
    std::error_code error;
    auto status = fs::symlink_status(source, error);
    if (error) {
      doing.failed(source, error);
      continue;
    }
    auto target = freeName(folder, leaf(source), fs::is_directory(status));
    if (copyTree(source, target, doing)) {
      made.push_back(std::move(target));
      if (files.cut) {
        removeTree(AT_FDCWD, source.c_str(), source, doing);
      }
    }
  }
  return made;
}

// What a failure to name something `name` says when something there already has the name.
std::string taken(std::string_view name) { return std::string(name) + " already exists."; }

std::vector<std::string> makeFolder(const std::string &folder, const std::string &name,
                                    Operations::Job &job) {
  auto path = join(folder, name);
  std::error_code error;
  if (!fs::create_directory(path, error) && !error) {
    error = std::make_error_code(std::errc::file_exists);
  }
  if (error) {
    job.failed(error == std::errc::file_exists
                   ? taken(name)
                   : "Could not make " + name + ": " + reason(error) + ".");
    return {};
  }
  return {std::move(path)};
}

std::vector<std::string> renameFile(const std::string &path, const std::string &name,
                                    Operations::Job &job) {
  auto target = join(parent(path), name);
  std::error_code error;
  // The entry itself, its name's case changed, is renamed; anything else with the name, which
  // volumes compare ignoring case, is left alone rather than replaced.
  if (!filesystem::sameName(leaf(path), name) && fs::exists(fs::symlink_status(target, error))) {
    job.failed(taken(name));
    return {};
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
    job.failed("Could not rename " + leaf(path) + ": " + reason(error) + ".");
    return {};
  }
  return {std::move(target)};
}

void removeFiles(const std::vector<std::string> &paths, Operations::Job &job) {
  Doing doing(job, "delete");
  count(paths, false, doing);
  for (const auto &path : paths) {
    doing.come(path);
    removeTree(AT_FDCWD, path.c_str(), path, doing);
  }
}
} // namespace

Progress Operations::Job::progress() const {
  std::lock_guard held(lock_);
  auto progress = progress_;
  auto now = std::chrono::steady_clock::now();
  progress.elapsed = began_ ? now - *began_ : std::chrono::nanoseconds(0);
  progress.working = counted_ ? now - *counted_ : std::chrono::nanoseconds(0);
  return progress;
}
void Operations::Job::began() {
  std::lock_guard held(lock_);
  began_ = std::chrono::steady_clock::now();
}
void Operations::Job::counted(uint64_t bytes, uint64_t entries) {
  std::lock_guard held(lock_);
  progress_.ofBytes = bytes;
  progress_.ofEntries = entries;
  counted_ = std::chrono::steady_clock::now();
}
void Operations::Job::copied(uint64_t bytes) {
  std::lock_guard held(lock_);
  progress_.bytes += bytes;
}
void Operations::Job::finishedEntry() {
  std::lock_guard held(lock_);
  ++progress_.entries;
}
void Operations::Job::failed(std::string why) {
  std::lock_guard held(lock_);
  progress_.failures.add(std::move(why));
}

Operations::Operations(base::Executor &executor) : executor_(executor), ending_(executor) {}

Operations::~Operations() { stop(); }

std::shared_ptr<Operations::Job> Operations::paste(FileList files, std::string folder, Done done) {
  return queue([files = std::move(files),
                folder = std::move(folder)](Job &job) { return pasteFiles(files, folder, job); },
               std::move(done));
}

void Operations::makeFolder(std::string folder, std::string name, Done done) {
  queue([folder = std::move(folder),
         name = std::move(name)](Job &job) { return files::makeFolder(folder, name, job); },
        std::move(done));
}

void Operations::rename(std::string path, std::string name, Done done) {
  queue([path = std::move(path),
         name = std::move(name)](Job &job) { return renameFile(path, name, job); },
        std::move(done));
}

std::shared_ptr<Operations::Job> Operations::remove(std::vector<std::string> paths, Done done) {
  return queue(
      [paths = std::move(paths)](Job &job) {
        removeFiles(paths, job);
        return std::vector<std::string>();
      },
      std::move(done));
}

std::shared_ptr<Operations::Job> Operations::queue(Work work, Done done) {
  if (stopping_) {
    return nullptr;
  }
  ++pending_;
  auto job = std::make_shared<Job>();
  {
    std::lock_guard held(lock_);
    requests_.push_back({job, std::move(work), std::move(done)});
  }
  waiting_.notify_one();
  if (!thread_.joinable()) {
    thread_ = std::thread([this] { run(); });
  }
  return job;
}

void Operations::run() {
  for (;;) {
    Request request;
    {
      std::unique_lock held(lock_);
      underWay_ = nullptr;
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
      underWay_ = request.job;
    }
    request.job->began();
    Result result;
    result.made = request.work(*request.job);
    result.failures = request.job->progress().failures;
    result.canceled = request.job->canceled();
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

void Operations::end() {
  *alive_ = false;
  {
    std::lock_guard held(lock_);
    stopping_ = true;
    requests_.clear();
    if (underWay_) {
      underWay_->cancel();
    }
  }
  waiting_.notify_all();
}

void Operations::stop() {
  end();
  if (thread_.joinable()) {
    thread_.join();
  }
  pending_ = 0;
}

base::Async<bool> Operations::finish() {
  end();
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
