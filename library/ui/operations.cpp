#include <algorithm>
#include <cerrno>
#include <chrono>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem/name.h>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sys/exchange.h>
#include <sys/stat.h>
#include <system_error>
#include <ui/files/operations.h>
#include <unistd.h>
#include <utility>

// Copying, moving, deleting and renaming files, making folders and undoing all of these on a thread
// of their own. See library/ui/files.md, Cut, copy, paste and delete, Undo, and New folders and
// renaming.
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
// meanwhile leads to nothing else. `path` is where it is, for failures. One `clearing` up what a
// request leaves half done goes on though it is over.
bool removeTree(int in, const char *name, const fs::path &path, Doing &doing,
                bool clearing = false) {
  if (doing.over() && !clearing) {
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
      emptied = removeTree(folder, found.c_str(), path / found, doing, clearing) && emptied;
    }
    ::closedir(listing);
    if (!emptied) {
      return false;
    }
  }
  if (folder < 0) {
    doing.job().deleting(path.string());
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

// A hidden name beside `path` that nothing has, for what is to take its place once it is whole.
std::string unusedName(const std::string &path) {
  for (unsigned attempt = 0;; ++attempt) {
    auto name = join(parent(path), "." + leaf(path) + ".new" + std::to_string(attempt));
    std::error_code error;
    if (!fs::exists(fs::symlink_status(name, error))) {
      return name;
    }
  }
}

// What is at a path, a link itself rather than where it leads, or nothing.
std::optional<struct stat> described(const std::string &path) {
  struct stat about = {};
  return ::lstat(path.c_str(), &about) == 0 ? std::optional(about) : std::nullopt;
}
bool isFolder(const std::optional<struct stat> &about) { return about && S_ISDIR(about->st_mode); }
bool sameEntry(const std::optional<struct stat> &one, const std::optional<struct stat> &other) {
  return one && other && one->st_dev == other->st_dev && one->st_ino == other->st_ino;
}

// Whether a file pasted into `folder` is in it already.
bool isIn(const std::string &path, const std::string &folder) {
  return within(parent(path), folder) && within(folder, parent(path));
}

// The names in a folder.
std::vector<std::string> namesIn(const std::string &folder, std::error_code &error) {
  std::vector<std::string> names;
  for (fs::directory_iterator next(folder, error), end; !error && next != end;
       next.increment(error)) {
    names.push_back(next->path().filename().string());
  }
  return names;
}

Clash::Side sideOf(const struct stat &about) {
  bool folder = S_ISDIR(about.st_mode);
  return {folder, folder ? 0 : static_cast<uint64_t>(about.st_size),
          static_cast<uint64_t>(std::max<time_t>(about.st_mtime, 0))};
}

// The names pasting `source` at `target` would find taken, going into a folder merged with one.
void findClashes(const std::string &source, const std::string &target, const TrashPlaces &places,
                 const Operations::Job &job, std::vector<Clash> &found) {
  auto from = described(source), there = described(target);
  if (job.canceled() || !from || !there || sameEntry(from, there)) {
    return;
  }
  if (!isFolder(from) || !isFolder(there)) {
    found.push_back(
        {source, target, sideOf(*from), sideOf(*there), trashFor(places, target) != nullptr});
    return;
  }
  std::error_code error;
  for (const auto &name : namesIn(source, error)) {
    findClashes(join(source, name), join(target, name), places, job, found);
  }
}

// Moves something to the Trash, making for the first on each volume a record of all of them.
class Trasher {
public:
  Trasher(const TrashPlaces &places, std::vector<std::string> paths)
      : places_(places), paths_(std::move(paths)) {}

  // Whether there is a Trash for `path`, which put() needs.
  bool takes(const std::string &path) const { return trashFor(places_, path); }
  std::error_code put(const std::string &path, std::string &held) {
    const auto *place = trashFor(places_, path);
    if (!place) {
      return std::make_error_code(std::errc::operation_not_supported);
    }
    auto &trashing = under_[place->device];
    if (!trashing) {
      trashing = std::make_unique<Trashing>(*place, paths_);
    }
    return trashing->put(path, held);
  }

private:
  const TrashPlaces &places_;
  std::vector<std::string> paths_;
  std::map<uint64_t, std::unique_ptr<Trashing>> under_;
};

// A paste, as the thread does it.
class Pasting {
public:
  Pasting(bool cut, const Choices &choices, const TrashPlaces &places, Doing &doing,
          Operations::Result &result)
      : cut_(cut), choices_(choices), trash_(places, replaced(choices)), doing_(doing),
        result_(result) {}

  // Puts what is at `source` at `target`, or, where that name is taken, does as was chosen. With
  // `within`, what moves within the volume only; what does not is left for a call without, once it
  // has been counted, and `crosses` set. Whether nothing of it was left behind.
  bool place(const std::string &source, std::string target, bool within, bool &crosses) {
    if (doing_.over()) {
      return false;
    }
    auto from = described(source);
    if (!from) {
      return doing_.failed(source, lastError());
    }
    auto there = described(target);
    if (cut_ && within && !sameVolume(*from, target)) {
      crosses = true;
      return false;
    }
    if (isFolder(from) && isFolder(there) && !sameEntry(from, there)) {
      return merge(source, target, within, crosses);
    }
    bool replacing = false;
    if (there) {
      auto chosen = choices_.find(target);
      auto choice = chosen == choices_.end() ? Choice::KeepBoth : chosen->second;
      if (choice == Choice::Skip) {
        doing_.job().copied(S_ISREG(from->st_mode) ? static_cast<uint64_t>(from->st_size) : 0);
        doing_.job().finishedEntry();
        return false;
      }
      replacing = choice == Choice::Replace;
      if (!replacing) {
        target = freeName(parent(target), leaf(target), isFolder(from));
      }
    }
    if (!put(source, *from, target, replacing)) {
      return false;
    }
    result_.made.push_back(std::move(target));
    return true;
  }

private:
  static std::vector<std::string> replaced(const Choices &choices) {
    std::vector<std::string> paths;
    for (const auto &[path, choice] : choices) {
      if (choice == Choice::Replace) {
        paths.push_back(path);
      }
    }
    return paths;
  }

  static bool sameVolume(const struct stat &from, const std::string &target) {
    struct stat folder = {};
    return ::stat(parent(target).c_str(), &folder) == 0 && folder.st_dev == from.st_dev;
  }

  // Puts what is in one folder into another. A folder moved goes once everything in it has.
  bool merge(const std::string &source, const std::string &target, bool within, bool &crosses) {
    std::error_code error;
    auto names = namesIn(source, error);
    bool whole = !error || doing_.failed(source, error);
    auto made = result_.made.size();
    for (const auto &name : names) {
      whole = place(join(source, name), join(target, name), within, crosses) && whole;
      if (doing_.over()) {
        return false;
      }
    }
    if (cut_ && whole) {
      if (::rmdir(source.c_str()) != 0) {
        return doing_.failed(source, lastError());
      }
      result_.steps.push_back({Step::Kind::Emptied, source, {}});
    }
    doing_.job().finishedEntry();
    // The folder merged into stands for what went into it.
    result_.made.resize(made);
    if (whole) {
      result_.made.push_back(target);
    }
    return whole;
  }

  // Moves what is replaced out of the way: to the Trash, or for good where there is none.
  bool setAside(const std::string &path) {
    if (!trash_.takes(path)) {
      return removeTree(AT_FDCWD, path.c_str(), path, doing_);
    }
    std::string held;
    if (auto error = trash_.put(path, held); error) {
      return doing_.failed(path, error, "replace");
    }
    result_.steps.push_back({Step::Kind::Trashed, path, std::move(held)});
    return true;
  }

  bool put(const std::string &source, const struct stat &from, const std::string &target,
           bool replacing) {
    std::error_code error;
    if (cut_ && sameVolume(from, target)) {
      if (replacing && !setAside(target)) {
        return false;
      }
      fs::rename(source, target, error);
      if (error) {
        return doing_.failed(source, error);
      }
      result_.steps.push_back({Step::Kind::Moved, source, target});
      return true;
    }
    // Copied under another name when it is to replace something, so that what is there stays until
    // all of it has come.
    auto to = replacing ? unusedName(target) : target;
    if (!copyTree(source, to, doing_)) {
      if (replacing) {
        removeTree(AT_FDCWD, to.c_str(), to, doing_, true);
      } else if (described(to)) {
        result_.steps.push_back({Step::Kind::Added, {}, to});
      }
      return false;
    }
    if (replacing) {
      if (!setAside(target)) {
        removeTree(AT_FDCWD, to.c_str(), to, doing_, true);
        return false;
      }
      fs::rename(to, target, error);
      if (error) {
        removeTree(AT_FDCWD, to.c_str(), to, doing_, true);
        return doing_.failed(source, error);
      }
    }
    if (cut_ && removeTree(AT_FDCWD, source.c_str(), source, doing_)) {
      result_.steps.push_back({Step::Kind::Moved, source, target});
    } else {
      result_.steps.push_back({Step::Kind::Added, {}, target});
    }
    return true;
  }

  bool cut_;
  const Choices &choices_;
  Trasher trash_;
  Doing &doing_;
  Operations::Result &result_;
};

void pasteFiles(const FileList &files, const std::string &folder, const Choices &choices,
                const TrashPlaces &places, Operations::Job &job, Operations::Result &result) {
  Doing doing(job, files.cut ? "move" : "copy");
  Pasting pasting(files.cut, choices, places, doing, result);
  std::vector<std::string> copying;
  for (const auto &source : files.paths) {
    if (doing.over()) {
      return;
    }
    if (files.cut && isIn(source, folder)) {
      continue;
    }
    if (within(folder, source)) {
      job.failed(leaf(source) + " cannot be pasted into itself.");
      continue;
    }
    // Between volumes a move is a copy and a delete.
    bool crosses = !files.cut;
    if (files.cut) {
      doing.come(source);
      pasting.place(source, join(folder, leaf(source)), true, crosses);
    }
    if (crosses) {
      copying.push_back(source);
    }
  }
  if (copying.empty()) {
    return;
  }
  count(copying, true, doing);
  for (const auto &source : copying) {
    if (doing.over()) {
      break;
    }
    doing.come(source);
    bool crosses = false;
    pasting.place(source, join(folder, leaf(source)), false, crosses);
  }
}

// What a failure to name something `name` says when something there already has the name.
std::string taken(std::string_view name) { return std::string(name) + " already exists."; }

void makeFolder(const std::string &folder, const std::string &name, Operations::Job &job,
                Operations::Result &result) {
  auto path = join(folder, name);
  std::error_code error;
  if (!fs::create_directory(path, error) && !error) {
    error = std::make_error_code(std::errc::file_exists);
  }
  if (error) {
    job.failed(error == std::errc::file_exists
                   ? taken(name)
                   : "Could not make " + name + ": " + reason(error) + ".");
    return;
  }
  result.steps.push_back({Step::Kind::Added, {}, path});
  result.made.push_back(std::move(path));
}

// Changes the capitals of an entry's name. Volumes take a name spelled with other capitals as the
// same name, which they refuse to rename an entry to, so it goes through a name nothing else has.
std::error_code recapitalize(const std::string &path, const std::string &target) {
  auto between = unusedName(target);
  std::error_code error;
  fs::rename(path, between, error);
  if (!error) {
    fs::rename(between, target, error);
    if (error) {
      std::error_code back;
      fs::rename(between, path, back);
    }
  }
  return error;
}

void renameFile(const std::string &path, const std::string &name, Operations::Job &job,
                Operations::Result &result) {
  auto target = join(parent(path), name);
  std::error_code error;
  // The entry itself, its name's case changed, is renamed; anything else with the name, which
  // volumes compare ignoring case, is left alone rather than replaced.
  if (filesystem::sameName(leaf(path), name)) {
    error = recapitalize(path, target);
  } else if (described(target)) {
    job.failed(taken(name));
    return;
  } else {
    fs::rename(path, target, error);
  }
  if (error) {
    job.failed("Could not rename " + leaf(path) + ": " + reason(error) + ".");
    return;
  }
  result.steps.push_back({Step::Kind::Moved, path, target});
  result.made.push_back(std::move(target));
}

// Renaming several things at once, as the thread does it.
class Renames {
public:
  Renames(const std::vector<Operations::Naming> &namings, Operations::Job &job,
          Operations::Result &result)
      : job_(job), result_(result) {
    for (const auto &naming : namings) {
      changes_.push_back({naming.path, join(parent(naming.path), naming.name)});
    }
  }

  void run() {
    job_.counted(0, changes_.size());
    // What is in a folder before the folder, so that each is where it was said to be.
    std::map<size_t, std::map<std::string, std::vector<size_t>>, std::greater<>> levels;
    for (size_t index = 0; index < changes_.size(); ++index) {
      const auto &from = changes_[index].from;
      levels[static_cast<size_t>(std::ranges::count(from, '/'))][parent(from)].push_back(index);
    }
    for (const auto &[depth, folders] : levels) {
      for (const auto &[folder, indexes] : folders) {
        renameIn(indexes);
      }
    }
    for (const auto &change : changes_) {
      if (change.done) {
        result_.made.push_back(now(change.from));
      }
    }
  }

private:
  struct Change {
    std::string from, to;
    bool done = false;
  };
  struct NameLess {
    bool operator()(const std::string &left, const std::string &right) const {
      return filesystem::compareNames(left, right) < 0;
    }
  };

  // Where what was at `path` is, once it and the folders it is in have been renamed.
  std::string now(const std::string &path) const {
    auto folder = parent(path);
    if (folder == path) {
      return path;
    }
    auto moved = moved_.find(path);
    return join(now(folder), leaf(moved == moved_.end() ? path : moved->second));
  }

  // Renames what is in one folder. What another of them has yet to leave the name of waits for it,
  // so the last of each chain goes first; and where they go around, as two exchanging names do, one
  // leaves for a name nothing has until the rest have gone.
  void renameIn(const std::vector<size_t> &indexes) {
    std::map<std::string, size_t, NameLess> had;
    for (auto index : indexes) {
      had.emplace(leaf(changes_[index].from), index);
    }
    for (auto index : indexes) {
      if (job_.canceled()) {
        return;
      }
      std::vector<size_t> chain;
      bool around = false;
      for (auto next = std::optional(index); next && !visited_.contains(*next);) {
        chain.push_back(*next);
        visited_.insert(*next);
        auto holder = had.find(leaf(changes_[*next].to));
        next = holder == had.end() ? std::nullopt : std::optional(holder->second);
        around = chain.size() > 1 && next == chain.front();
      }
      std::string between;
      if (around) {
        between = setAside(changes_[chain.front()]);
      }
      while (!chain.empty()) {
        auto &change = changes_[chain.back()];
        chain.pop_back();
        if (chain.empty() && !between.empty()) {
          bringBack(change, between);
        } else {
          rename(change);
        }
        job_.finishedEntry();
      }
    }
  }

  void rename(Change &change) {
    std::error_code error;
    if (filesystem::sameName(leaf(change.from), leaf(change.to))) {
      error = recapitalize(change.from, change.to);
    } else if (described(change.to)) {
      error = std::make_error_code(std::errc::file_exists);
    } else {
      fs::rename(change.from, change.to, error);
    }
    finished(change, change.from, error);
  }

  std::string setAside(const Change &change) {
    auto between = unusedName(change.from);
    std::error_code error;
    fs::rename(change.from, between, error);
    if (error) {
      // Renaming it in its turn says why.
      return {};
    }
    result_.steps.push_back({Step::Kind::Moved, change.from, between});
    return between;
  }

  // Gives what setAside() took its new name, or its old one back.
  void bringBack(Change &change, const std::string &between) {
    std::error_code error;
    if (described(change.to)) {
      error = std::make_error_code(std::errc::file_exists);
    } else {
      fs::rename(between, change.to, error);
    }
    if (error) {
      auto back = freeName(parent(change.from), leaf(change.from), isFolder(described(between)));
      std::error_code ignored;
      fs::rename(between, back, ignored);
      if (!ignored) {
        result_.steps.push_back({Step::Kind::Moved, between, back});
      }
    }
    finished(change, between, error);
  }

  void finished(Change &change, const std::string &from, const std::error_code &error) {
    if (error) {
      job_.failed(error == std::errc::file_exists
                      ? "Could not rename " + leaf(change.from) + ": " + taken(leaf(change.to))
                      : "Could not rename " + leaf(change.from) + ": " + reason(error) + ".");
      return;
    }
    change.done = true;
    moved_[change.from] = change.to;
    result_.steps.push_back({Step::Kind::Moved, from, change.to});
  }

  Operations::Job &job_;
  Operations::Result &result_;
  std::vector<Change> changes_;
  std::set<size_t> visited_;
  std::map<std::string, std::string> moved_; // what was renamed, from where to where
};

void trashFiles(const std::vector<std::string> &paths, const TrashPlaces &places,
                Operations::Job &job, Operations::Result &result) {
  Doing doing(job, "delete");
  job.counted(0, paths.size());
  Trasher trash(places, paths);
  for (const auto &path : paths) {
    if (doing.over()) {
      return;
    }
    doing.come(path);
    std::string held;
    if (auto error = trash.put(path, held); error) {
      doing.failed(path, error);
      continue;
    }
    result.steps.push_back({Step::Kind::Trashed, path, std::move(held)});
    job.finishedEntry();
  }
}

// Undoing a request's steps, as the thread does it.
class Undoing {
public:
  Undoing(const std::vector<Step> &steps, const TrashPlaces &places, Doing &doing,
          Operations::Result &result)
      : trash_(places, added(steps)), doing_(doing), result_(result) {}

  void undo(const Step &step) {
    doing_.come(step.kind == Step::Kind::Added ? step.to : step.from);
    switch (step.kind) {
    case Step::Kind::Moved:
      moveBack(step);
      return;
    case Step::Kind::Added:
      takeAway(step.to);
      return;
    case Step::Kind::Trashed:
      putBack(step);
      return;
    case Step::Kind::Emptied:
      if (::mkdir(step.from.c_str(), 0755) != 0) {
        doing_.failed(step.from, lastError(), "put back");
        return;
      }
      result_.steps.push_back({Step::Kind::Added, {}, step.from});
      return;
    }
  }

private:
  static std::vector<std::string> added(const std::vector<Step> &steps) {
    std::vector<std::string> paths;
    for (const auto &step : steps) {
      if (step.kind == Step::Kind::Added) {
        paths.push_back(step.to);
      }
    }
    return paths;
  }

  bool refused(const std::string &path) {
    doing_.failed(path, std::make_error_code(std::errc::file_exists), "put back");
    return false;
  }

  void moveBack(const Step &step) {
    std::error_code error;
    if (isIn(step.to, parent(step.from)) && filesystem::sameName(leaf(step.from), leaf(step.to))) {
      error = recapitalize(step.to, step.from);
    } else if (described(step.from)) {
      refused(step.from);
      return;
    } else {
      fs::rename(step.to, step.from, error);
    }
    if (error == std::errc::cross_device_link) {
      if (!copyTree(step.to, step.from, doing_)) {
        return;
      }
      if (!removeTree(AT_FDCWD, step.to.c_str(), step.to, doing_)) {
        result_.steps.push_back({Step::Kind::Added, {}, step.from});
        return;
      }
    } else if (error) {
      doing_.failed(step.from, error, "put back");
      return;
    }
    result_.steps.push_back({Step::Kind::Moved, step.to, step.from});
    result_.made.push_back(step.from);
  }

  void takeAway(const std::string &path) {
    if (isFolder(described(path)) && ::rmdir(path.c_str()) == 0) {
      result_.steps.push_back({Step::Kind::Emptied, path, {}});
      return;
    }
    if (!trash_.takes(path)) {
      removeTree(AT_FDCWD, path.c_str(), path, doing_);
      return;
    }
    std::string held;
    if (auto error = trash_.put(path, held); error) {
      doing_.failed(path, error, "delete");
      return;
    }
    result_.steps.push_back({Step::Kind::Trashed, path, std::move(held)});
  }

  void putBack(const Step &step) {
    if (described(step.from)) {
      refused(step.from);
      return;
    }
    // The folder it was in may have gone since.
    std::error_code error;
    fs::create_directories(parent(step.from), error);
    fs::rename(step.to, step.from, error);
    if (error) {
      doing_.failed(step.from, error, "put back");
      return;
    }
    leftTrash(step.to);
    result_.steps.push_back({Step::Kind::Added, {}, step.from});
    result_.made.push_back(step.from);
  }

  Trasher trash_;
  Doing &doing_;
  Operations::Result &result_;
};

void undoSteps(const std::vector<Step> &steps, const TrashPlaces &places, Operations::Job &job,
               Operations::Result &result) {
  Doing doing(job, "undo");
  // Only what moves between volumes takes long enough to say how far it has come.
  std::vector<std::string> copying;
  for (const auto &step : steps) {
    struct stat folder = {};
    auto now = step.kind == Step::Kind::Moved ? described(step.to) : std::nullopt;
    if (now && ::stat(parent(step.from).c_str(), &folder) == 0 && folder.st_dev != now->st_dev) {
      copying.push_back(step.to);
    }
  }
  if (!copying.empty()) {
    count(copying, true, doing);
  }
  Undoing undoing(steps, places, doing, result);
  for (size_t left = steps.size(); left > 0 && !doing.over(); --left) {
    undoing.undo(steps[left - 1]);
  }
}

void removeFiles(const std::vector<std::string> &paths, Operations::Job &job,
                 Operations::Result &result) {
  Doing doing(job, "delete");
  count(paths, false, doing);
  for (const auto &path : paths) {
    doing.come(path);
    if (removeTree(AT_FDCWD, path.c_str(), path, doing)) {
      leftTrash(path);
      result.gone.push_back(path);
    }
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

void Operations::Job::deleting(const std::string &path) const {
  if (deleting_) {
    deleting_(path);
  }
}

Operations::Operations(base::Executor &executor,
                       std::function<void(const std::string &path)> deleting)
    : executor_(executor), deleting_(std::move(deleting)), ending_(executor) {}

Operations::~Operations() { stop(); }

std::shared_ptr<Operations::Job> Operations::paste(FileList files, std::string folder,
                                                   Choices choices, TrashPlaces places, Done done) {
  return queue(
      [files = std::move(files), folder = std::move(folder), choices = std::move(choices),
       places = std::move(places)](Job &job, Result &result) {
        pasteFiles(files, folder, choices, places, job, result);
      },
      std::move(done));
}

void Operations::clashes(FileList files, std::string folder, TrashPlaces places,
                         std::function<void(std::vector<Clash>)> done) {
  auto found = std::make_shared<std::vector<Clash>>();
  queue(
      [files = std::move(files), folder = std::move(folder), places = std::move(places),
       found](Job &job, Result &) {
        for (const auto &path : files.paths) {
          if (!isIn(path, folder) && !within(folder, path)) {
            findClashes(path, join(folder, leaf(path)), places, job, *found);
          }
        }
      },
      [found, done = std::move(done)](const Result &) { done(std::move(*found)); });
}

std::shared_ptr<Operations::Job> Operations::trash(std::vector<std::string> paths,
                                                   TrashPlaces places, Done done) {
  return queue([paths = std::move(paths), places = std::move(places)](
                   Job &job, Result &result) { trashFiles(paths, places, job, result); },
               std::move(done));
}

void Operations::untrashable(std::vector<std::string> paths, TrashPlaces places, bool undoing,
                             std::function<void(std::vector<std::string>)> done) {
  auto found = std::make_shared<std::vector<std::string>>();
  queue(
      [paths = std::move(paths), places = std::move(places), undoing, found](Job &, Result &) {
        for (const auto &path : paths) {
          std::error_code error;
          if (undoing && isFolder(described(path)) && namesIn(path, error).empty() && !error) {
            continue;
          }
          if (described(path) && !trashFor(places, path)) {
            found->push_back(path);
          }
        }
      },
      [found, done = std::move(done)](const Result &) { done(std::move(*found)); });
}

std::shared_ptr<Operations::Job> Operations::undo(std::vector<Step> steps, TrashPlaces places,
                                                  Done done) {
  return queue([steps = std::move(steps), places = std::move(places)](
                   Job &job, Result &result) { undoSteps(steps, places, job, result); },
               std::move(done));
}

void Operations::trashed(TrashPlaces places, std::function<void(std::vector<Trashed>)> done) {
  auto found = std::make_shared<std::vector<Trashed>>();
  queue([places = std::move(places), found](Job &, Result &) { *found = files::trashed(places); },
        [found, done = std::move(done)](const Result &) { done(std::move(*found)); });
}

void Operations::measure(std::vector<std::string> folders,
                         std::function<void(std::map<std::string, uint64_t>)> done) {
  auto found = std::make_shared<std::map<std::string, uint64_t>>();
  queue(
      [folders = std::move(folders), found](Job &job, Result &) {
        for (const auto &folder : folders) {
          uint64_t bytes = 0;
          std::error_code error;
          for (fs::recursive_directory_iterator next(folder, error), end; !error && next != end;
               next.increment(error)) {
            if (job.canceled()) {
              return;
            }
            std::error_code unread;
            auto size = next->is_regular_file(unread) && !next->is_symlink(unread)
                            ? next->file_size(unread)
                            : 0;
            bytes += unread ? 0 : size;
          }
          (*found)[folder] = bytes;
        }
      },
      [found, done = std::move(done)](const Result &) { done(std::move(*found)); });
}

void Operations::makeFolder(std::string folder, std::string name, Done done) {
  queue([folder = std::move(folder), name = std::move(name)](
            Job &job, Result &result) { files::makeFolder(folder, name, job, result); },
        std::move(done));
}

void Operations::rename(std::string path, std::string name, Done done) {
  queue([path = std::move(path),
         name = std::move(name)](Job &job, Result &result) { renameFile(path, name, job, result); },
        std::move(done));
}

std::shared_ptr<Operations::Job> Operations::rename(std::vector<Naming> namings, Done done) {
  return queue([namings = std::move(namings)](
                   Job &job, Result &result) { Renames(namings, job, result).run(); },
               std::move(done));
}

std::shared_ptr<Operations::Job> Operations::remove(std::vector<std::string> paths, Done done) {
  return queue(
      [paths = std::move(paths)](Job &job, Result &result) { removeFiles(paths, job, result); },
      std::move(done));
}

std::shared_ptr<Operations::Job> Operations::queue(Work work, Done done) {
  if (stopping_) {
    return nullptr;
  }
  ++pending_;
  auto job = std::make_shared<Job>();
  job->deleting_ = deleting_;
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
    request.work(*request.job, result);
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
