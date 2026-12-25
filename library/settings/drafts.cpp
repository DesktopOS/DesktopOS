#include <settings/drafts.h>

#include "files.h"

#include <algorithm>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <random>
#include <settings/json.h>
#include <settings/state.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace desktop::settings::drafts {
namespace {

// A draft is one line of JSON saying what it is of, then its text as it is. What holds a draft is a
// lock on a file beside it, since the draft itself is replaced each time it is written.
constexpr std::string_view kDraft = ".draft";
constexpr std::string_view kLock = ".lock";

// The longest first line, which bounds what listing a directory reads of each file.
constexpr size_t kLongestAbout = 64 * 1024;

std::string beside(const std::string &directory, std::string_view id, std::string_view suffix) {
  std::string path = directory;
  path.push_back('/');
  path.append(id);
  path.append(suffix);
  return path;
}

// Takes the lock on a draft's lock file, making the file with `make`. The descriptor, or -1.
int lock(const std::string &directory, std::string_view id, bool make) {
  auto path = beside(directory, id, kLock);
  int file = ::open(path.c_str(), O_RDWR | O_CLOEXEC | (make ? O_CREAT : 0), 0600);
  if (file < 0) {
    return -1;
  }
  if (::flock(file, LOCK_EX | LOCK_NB) != 0) {
    ::close(file);
    return -1;
  }
  return file;
}

bool held(const std::string &directory, std::string_view id) {
  auto path = beside(directory, id, kLock);
  int file = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
  if (file < 0) {
    return false;
  }
  auto taken = ::flock(file, LOCK_EX | LOCK_NB) != 0;
  ::close(file);
  return taken;
}

// The first line of a draft's file as JSON, and how long the line is with its newline.
std::optional<Value> aboutOf(std::string_view bytes, size_t &length) {
  auto end = bytes.substr(0, kLongestAbout).find('\n');
  Value about;
  Diagnostic error;
  if ((end == std::string_view::npos) || !parseJson(bytes.substr(0, end), about, error) ||
      !about.isObject()) {
    return std::nullopt;
  }
  length = end + 1;
  return about;
}
} // namespace

std::string directory(std::string_view program) { return state::file(program, "Drafts"); }

std::string newId() {
  std::random_device random;
  char text[33];
  std::snprintf(text, sizeof(text), "%08x%08x%08x%08x", random(), random(), random(), random());
  return text;
}

bool usable(std::string_view id) {
  return !id.empty() && (id.size() <= 64) && std::ranges::all_of(id, [](char character) {
    return ((character >= 'a') && (character <= 'z')) ||
           ((character >= 'A') && (character <= 'Z')) ||
           ((character >= '0') && (character <= '9')) || (character == '-');
  });
}

Hold::~Hold() {
  if (file_ < 0) {
    return;
  }
  // A name with no draft leaves nothing behind. The lock file goes while it is locked, so a window
  // taking the name meanwhile finds it held or makes the file anew.
  struct stat about{};
  if (::stat(path().c_str(), &about) != 0) {
    ::unlink(beside(directory_, id_, kLock).c_str());
  }
  ::close(file_);
}

Hold::Hold(Hold &&other) noexcept
    : directory_(std::move(other.directory_)), id_(std::move(other.id_)),
      file_(std::exchange(other.file_, -1)) {}

Hold &Hold::operator=(Hold &&other) noexcept {
  if (this != &other) {
    Hold gone(std::move(*this));
    directory_ = std::move(other.directory_);
    id_ = std::move(other.id_);
    file_ = std::exchange(other.file_, -1);
  }
  return *this;
}

Hold Hold::take(const std::string &directory, std::string_view id) {
  Hold hold;
  if (!usable(id)) {
    return hold;
  }
  for (size_t at = directory.find('/', 1); at != std::string::npos;
       at = directory.find('/', at + 1)) {
    ::mkdir(directory.substr(0, at).c_str(), 0700);
  }
  ::mkdir(directory.c_str(), 0700);

  // One whose window was closing may have removed the file as this opened it, which then locks a
  // file nothing else can find: the name's file is looked at again.
  for (int attempt = 0; attempt < 4; ++attempt) {
    int file = lock(directory, id, true);
    if (file < 0) {
      return hold;
    }
    struct stat locked{}, named{};
    if ((::fstat(file, &locked) == 0) &&
        (::stat(beside(directory, id, kLock).c_str(), &named) == 0) &&
        (locked.st_ino == named.st_ino) && (locked.st_dev == named.st_dev)) {
      hold.directory_ = directory;
      hold.id_ = id;
      hold.file_ = file;
      return hold;
    }
    ::close(file);
  }
  return hold;
}

std::string Hold::path() const { return beside(directory_, id_, kDraft); }

std::optional<Draft> Hold::read(Diagnostic &error) const {
  std::string bytes;
  bool missing = false;
  if (!valid() || !files::read(path(), bytes, missing, error) || missing) {
    return std::nullopt;
  }
  size_t length = 0;
  auto about = aboutOf(bytes, length);
  if (!about) {
    error = {path(), "it is not a draft"};
    return std::nullopt;
  }
  bytes.erase(0, length);
  return Draft{std::move(*about), std::move(bytes)};
}

bool Hold::write(const Draft &draft, Diagnostic &error) const {
  std::string bytes;
  if (!valid() || !draft.about.isObject()) {
    error = {path(), "it is not held, or not an object"};
    return false;
  }
  if (!formatJson(draft.about, bytes, error, false)) {
    return false;
  }
  if (bytes.size() >= kLongestAbout) {
    error = {path(), "what it is of is too long"};
    return false;
  }
  bytes.push_back('\n');
  bytes.append(draft.text);
  return files::write(path(), bytes, error);
}

void Hold::remove() const {
  if (valid()) {
    ::unlink(path().c_str());
  }
}

std::vector<Listed> list(const std::string &directory) {
  std::vector<Listed> found;
  auto *entries = ::opendir(directory.c_str());
  if (!entries) {
    return found;
  }
  while (const auto *entry = ::readdir(entries)) {
    std::string_view name = entry->d_name;
    if (!name.ends_with(kDraft)) {
      continue;
    }
    name.remove_suffix(kDraft.size());
    int file =
        usable(name) ? ::open(beside(directory, name, kDraft).c_str(), O_RDONLY | O_CLOEXEC) : -1;
    if (file < 0) {
      continue;
    }
    struct stat about{};
    std::string first(kLongestAbout, '\0');
    size_t length = 0;
    while (length < first.size()) {
      auto count = ::read(file, first.data() + length, first.size() - length);
      if (count <= 0) {
        break;
      }
      length += static_cast<size_t>(count);
    }
    first.resize(length);
    auto known = ::fstat(file, &about) == 0;
    ::close(file);
    size_t line = 0;
    if (auto value = known ? aboutOf(first, line) : std::nullopt) {
      found.push_back({std::string(name), std::move(*value),
                       static_cast<uint64_t>(about.st_size) - line,
                       static_cast<int64_t>(about.st_mtime), held(directory, name)});
    }
  }
  ::closedir(entries);
  std::ranges::sort(found, [](const Listed &left, const Listed &right) {
    return (left.written != right.written) ? left.written > right.written : left.id < right.id;
  });
  return found;
}
} // namespace desktop::settings::drafts
