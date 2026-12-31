#include "filetypes.h"
#include "textsearch.h"
#include <algorithm>
#include <base/log.h>
#include <base/rpc/client.h>
#include <base/vfs.h>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <sys/stat.h>
#include <thread>
#include <ui/files/search.h>
#include <ui/files/trash.h>
#include <ui/host.h>
#include <unistd.h>
#include <utility>

// Walking the folders below one for what a browser seeks. See library/ui/files.md#searching.
namespace desktop::ui::files {
namespace {
using Clock = std::chrono::steady_clock;

// The most a search finds, since a person narrows what they seek long before.
constexpr size_t kMost = 10000;

// How long a search waits before it starts, so that what is still being typed starts none, and how
// often it says what it has found.
constexpr auto kSettle = std::chrono::milliseconds(150), kPause = std::chrono::milliseconds(10);
constexpr auto kToldEvery = std::chrono::milliseconds(100);

std::string below(const std::string &folder, std::string_view name) {
  auto path = folder == "/" ? std::string() : folder;
  return path.append("/").append(name);
}

// One search, on the thread doing it. Folders are read through their own channels rather than the
// C library, which gives no sizes or times with the names and walks each path from the root.
class Walk {
public:
  Walk(const Query &query, const Operations::Job &job, std::function<void(Found)> tell)
      : query_(query), job_(job), tell_(std::move(tell)), text_(query.text) {}

  void run() {
    // Only a whole search follows a key.
    for (auto start = Clock::now(); query_.paths.empty() && Clock::now() - start < kSettle;) {
      if (job_.canceled()) {
        return;
      }
      std::this_thread::sleep_for(kPause);
    }
    auto start = told_ = Clock::now();
    base::Channel channel;
    uint64_t device = 0;
    if (vfs::openRoot(channel, device) != SystemCallError::kSuccess) {
      ++unread_;
      tell(true);
      return;
    }
    base::rpc::Client transport(std::move(channel), rpc::Directory::kInterfaceId);
    rpc::Directory::Client root(transport);
    root_ = &root;
    device_ = device;
    if (query_.paths.empty()) {
      walk(query_.folder);
    }
    for (const auto &path : query_.paths) {
      if (!over()) {
        lookAt(path);
      }
    }
    tell(true);
    base::logDebug(
        "Searched %zu names and %zu files in %lld ms.", names_, files_,
        static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count()));
  }

private:
  // A folder on the way to the one being read: its channel, which the folders in it are opened
  // from, and those still to go into.
  struct Level {
    std::string path;
    uint64_t device = 0;
    std::unique_ptr<base::rpc::Client> transport; // null for the root
    std::unique_ptr<rpc::Directory::Client> opened;
    rpc::Directory::Client *directory = nullptr;
    std::vector<std::string> folders;
    size_t next = 0;
  };

  bool over() const { return job_.canceled() || found_ == kMost; }

  // Reads a folder and everything below it. Each folder's own entries come before what is in the
  // folders among them.
  void walk(const std::string &path) {
    std::vector<Level> levels;
    if (path == "/") {
      levels.push_back({.path = path, .device = device_, .directory = root_});
    } else {
      auto opened = vfs::openPath(*root_, path, device_);
      if (!opened.directory.valid()) {
        ++unread_;
        return;
      }
      levels.push_back(level(path, opened.device, std::move(opened.directory)));
    }
    read(levels.back());
    while (!levels.empty() && !over()) {
      auto &at = levels.back();
      if (at.next == at.folders.size()) {
        levels.pop_back();
        continue;
      }
      const auto &name = at.folders[at.next++];
      auto request = at.directory->openDirectoryRequest();
      request.setName(name.c_str());
      auto answer = request.send().wait();
      if (!answer.ok()) {
        // One that has gone since it was listed holds nothing.
        unread_ += answer.status() != SystemCallError::kNotFound;
        continue;
      }
      // A search stays on the volume it began on, but one of the namespace's own top folder takes
      // in the volumes mounted there.
      auto device = answer.results().getDevice() ? answer.results().getDevice() : at.device;
      if (device != at.device && at.path != "/") {
        continue;
      }
      auto within = level(below(at.path, name), device, answer.handles.directory.take());
      read(within);
      levels.push_back(std::move(within));
    }
  }

  static Level level(std::string path, uint64_t device, base::Channel channel) {
    Level level{.path = std::move(path), .device = device};
    level.transport =
        std::make_unique<base::rpc::Client>(std::move(channel), rpc::Directory::kInterfaceId);
    level.opened = std::make_unique<rpc::Directory::Client>(*level.transport);
    level.directory = level.opened.get();
    return level;
  }

  // Goes over the names in a folder, and then the contents of the files among them.
  void read(Level &level) {
    std::vector<Item> files;
    for (uint32_t cursor = 0; !over();) {
      auto request = level.directory->listRequest();
      request.setCursor(cursor);
      auto answer = request.send().wait();
      if (!answer.ok()) {
        ++unread_;
        break;
      }
      for (auto entry : answer.results().getEntries()) {
        Item item;
        item.name = entry.getName().cStr();
        item.folder = entry.getKind() == ::Kind::DIRECTORY;
        item.size = entry.getSize();
        item.modified = entry.getModified();
        item.allocated = entry.getAllocated();
        item.path = below(level.path, item.name);
        consider(std::move(item), entry.getKind(), level.folders, files);
      }
      cursor = answer.results().getNext();
      if (!answer.results().getMore()) {
        break;
      }
    }
    for (auto &file : files) {
      if (over()) {
        return;
      }
      if (holds(file.path)) {
        add(std::move(file));
      }
      pace();
    }
    pace();
  }

  // Adds an entry whose name holds what is sought, and otherwise puts it among the files to look
  // in; and puts a folder among those to go into.
  void consider(Item item, ::Kind kind, std::vector<std::string> &folders,
                std::vector<Item> &files) {
    ++names_;
    if (over() || (!query_.hidden && item.hidden())) {
      return;
    }
    if (item.folder && std::ranges::find(query_.without, item.path) == query_.without.end()) {
      folders.push_back(item.name);
    }
    if (!filesystem::nameHolds(item.name, query_.text)) {
      if (query_.contents && kind == ::Kind::FILE && item.size &&
          query_.filter.matches(item.name)) {
        files.push_back(std::move(item));
      }
      return;
    }
    // The browser has the names in the folder it shows.
    if (parent(item.path) == query_.folder) {
      return;
    }
    if (kind == ::Kind::SYMLINK) {
      // Shown as what it leads to, and not gone into, since that is elsewhere or was seen already.
      auto target = vfs::openPath(*root_, item.path, device_);
      item.folder = target.ok() && target.directory.valid();
    }
    if (item.folder || query_.filter.matches(item.name)) {
      add(std::move(item));
    }
  }

  // Looks at one path, with everything in it, where a walk of the folder would come to it.
  void lookAt(const std::string &path) {
    struct stat folder = {}, about = {};
    if (::stat(query_.folder.c_str(), &folder) != 0 || ::lstat(path.c_str(), &about) != 0 ||
        (about.st_dev != folder.st_dev && query_.folder != "/")) {
      return;
    }
    for (auto at = path; at != query_.folder; at = parent(at)) {
      if (at == "/" || (!query_.hidden && leaf(at).starts_with('.')) ||
          std::ranges::find(query_.without, at) != query_.without.end()) {
        return;
      }
    }
    Item item;
    item.name = leaf(path);
    item.folder = S_ISDIR(about.st_mode);
    item.size = item.folder ? 0 : static_cast<uint64_t>(about.st_size);
    item.modified = static_cast<uint64_t>(std::max<time_t>(about.st_mtime, 0));
    item.allocated = static_cast<uint64_t>(about.st_blocks) * 512;
    item.path = path;
    std::vector<std::string> folders;
    std::vector<Item> files;
    auto kind = item.folder              ? ::Kind::DIRECTORY
                : S_ISLNK(about.st_mode) ? ::Kind::SYMLINK
                : S_ISREG(about.st_mode) ? ::Kind::FILE
                                         : ::Kind::STREAM;
    consider(std::move(item), kind, folders, files);
    if (!files.empty() && holds(files.front().path)) {
      add(std::move(files.front()));
    }
    if (!folders.empty()) {
      walk(path);
    }
  }

  // Whether what is sought is in a file.
  bool holds(const std::string &path) {
    auto file = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (file < 0) {
      unread_ += errno != ENOENT;
      return false;
    }
    ++files_;
    bool held = text_.in([&](char *into, size_t count) -> ssize_t {
      pace();
      if (job_.canceled()) {
        return 0;
      }
      auto read = ::read(file, into, count);
      unread_ += read < 0;
      return read;
    });
    ::close(file);
    return held;
  }

  void add(Item item) {
    if (found_ == kMost) {
      return;
    }
    item.type = fileTypes().describe(item.name, item.folder);
    items_.push_back(std::move(item));
    ++found_;
  }

  // Says what was found since the last time, once that is a while ago.
  void pace() {
    if ((!items_.empty() || unread_) && Clock::now() - told_ >= kToldEvery) {
      tell(false);
    }
  }
  void tell(bool done) {
    told_ = Clock::now();
    tell_({std::exchange(items_, {}), done, done && found_ == kMost, std::exchange(unread_, 0)});
  }

  const Query &query_;
  const Operations::Job &job_;
  std::function<void(Found)> tell_;
  TextSearch text_;
  rpc::Directory::Client *root_ = nullptr;
  uint64_t device_ = 0;
  std::vector<Item> items_; // not told of yet
  size_t found_ = 0, unread_ = 0;
  size_t names_ = 0, files_ = 0; // gone over, for the log
  Clock::time_point told_;
};
} // namespace

std::shared_ptr<Operations::Job> Operations::search(Query query, std::function<void(Found)> found) {
  auto told = std::make_shared<std::function<void(Found)>>(std::move(found));
  return queue(
      [this, query = std::move(query), told, alive = std::weak_ptr<bool>(alive_)](Job &job,
                                                                                  Result &) {
        Walk walk(query, job, [&](Found some) {
          executor_.post([told, alive, some = std::move(some)]() mutable {
            if (auto living = alive.lock(); living && *living) {
              (*told)(std::move(some));
            }
          });
        });
        walk.run();
      },
      {});
}

void Search::look(std::optional<Query> query, uint64_t request) {
  if (request != request_) {
    for (const auto &job : std::exchange(jobs_, {})) {
      job->cancel();
    }
    request_ = request;
  }
  if (query && running_) {
    host_.perform([this, query = std::move(*query), request] { return begin(query, request); });
  }
}

base::Async<bool> Search::begin(Query query, uint64_t request) {
  auto places = co_await trashPlaces(executor_);
  if (!running_ || request != request_) {
    co_return false;
  }
  for (auto &place : places) {
    query.without.push_back(std::move(place.folder));
  }
  if (auto job = operations_.search(std::move(query), [this, request](Found found) {
        browser_.found(request, std::move(found));
        host_.invalidate();
      })) {
    jobs_.push_back(std::move(job));
  }
  co_return true;
}

void Search::stop() {
  running_ = false;
  operations_.stop();
}

base::Async<bool> Search::finish() {
  running_ = false;
  co_return co_await operations_.finish();
}
} // namespace desktop::ui::files
