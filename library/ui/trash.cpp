#include <algorithm>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <settings/state.h>
#include <sys/stat.h>
#include <ui/files/browser.h>
#include <ui/files/trash.h>
#include <unistd.h>
#include <utility>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// The Trash. A volume's is a folder holding, for each request that deleted something, a folder
// named for when, and beside it a record of the same name: when it was, and where each item was,
// by its path on the volume, which is mounted elsewhere on another computer. Each item is in a
// folder of its own named for its place in that list, so names never clash:
//
//   1798646400.json     {"deleted": 1798646400, "from": ["Home/a.txt", "Home/b.txt"]}
//   1798646400/0/a.txt
//   1798646400/1/b.txt
namespace desktop::ui::files {
namespace {
namespace fs = std::filesystem;

constexpr std::string_view kFormat = "desktopfs";
constexpr std::string_view kSystemVolume = "/Desktop", kUserVolume = "/User";

// The user volume keeps its Trash with what programs keep for themselves, and another volume a
// hidden folder at its top, which goes once it holds nothing.
constexpr std::string_view kUserTrash = "/User/State/Files/Trash", kOtherTrash = ".Trash";

constexpr std::string_view kRecord = ".json";
constexpr const char *kDeleted = "deleted", *kFrom = "from";

std::error_code lastError() { return {errno, std::generic_category()}; }

// The path with every link on the way to its last name followed, or empty when it leads nowhere.
std::string resolved(const std::string &path) {
  char folder[PATH_MAX];
  return ::realpath(parent(path).c_str(), folder) ? join(folder, leaf(path)) : std::string();
}

// A path as a person knows it, for one on the user volume in the home folder.
std::string familiar(std::string path) {
  auto home = std::string(kUserVolume) + "/Home";
  return path.starts_with(home + "/") ? path.substr(kUserVolume.size()) : path;
}
} // namespace

base::Async<TrashPlaces> trashPlaces(base::Executor &executor) {
  TrashPlaces places;
  auto opened = co_await base::openService(executor, "vfs");
  if (!opened.ok()) {
    co_return places;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Vfs::kInterfaceId);
  rpc::Vfs::Client vfs(transport);
  transport.start();
  auto answer = co_await vfs.mountsRequest().send();
  transport.stop();
  if (!answer.ok()) {
    base::logWarning("The volumes with a Trash could not be learned (%ld).",
                     static_cast<long>(answer.status()));
    co_return places;
  }
  for (auto mount : answer.results().getMounts()) {
    std::string target = mount.getTarget().cStr();
    if (std::string_view(mount.getFormat().cStr()) != kFormat || mount.getReadOnly() ||
        mount.getLocked() || mount.getSnapshot().size() || target == kSystemVolume) {
      continue;
    }
    auto folder = target == kUserVolume ? std::string(kUserTrash) : join(target, kOtherTrash);
    places.push_back({std::move(target), mount.getDevice(), std::move(folder)});
  }
  co_return places;
}

const TrashPlace *trashFor(const TrashPlaces &places, const std::string &path) {
  struct stat folder = {}, entry = {};
  if (::stat(parent(path).c_str(), &folder) != 0 || ::lstat(path.c_str(), &entry) != 0 ||
      folder.st_dev != entry.st_dev) {
    return nullptr;
  }
  auto place = std::ranges::find(places, static_cast<uint64_t>(entry.st_dev), &TrashPlace::device);
  auto whole = resolved(path);
  if (place == places.end() || !within(whole, place->volume) || within(whole, place->folder) ||
      within(place->folder, whole)) {
    return nullptr;
  }
  return &*place;
}

Trashing::Trashing(const TrashPlace &place, std::vector<std::string> paths)
    : place_(place), paths_(std::move(paths)) {}

Trashing::~Trashing() {
  // Nothing was moved after all, so the record goes too.
  if (!folder_.empty() && ::rmdir(folder_.c_str()) == 0) {
    ::unlink((folder_ + std::string(kRecord)).c_str());
    ::rmdir(place_.folder.c_str());
  }
}

std::error_code Trashing::begin() {
  std::error_code error;
  if (fs::create_directories(place_.folder, error); error) {
    return error;
  }
  auto now = static_cast<int64_t>(std::time(nullptr));
  std::string folder;
  for (unsigned attempt = 1;; ++attempt) {
    folder = join(place_.folder,
                  std::to_string(now) + (attempt > 1 ? "-" + std::to_string(attempt) : ""));
    if (::mkdir(folder.c_str(), 0700) == 0) {
      break;
    }
    if (errno != EEXIST) {
      return lastError();
    }
  }
  settings::Value::Array from;
  for (const auto &path : paths_) {
    auto whole = resolved(path);
    from.emplace_back(within(whole, place_.volume) && whole.size() > place_.volume.size()
                          ? whole.substr(place_.volume.size() + 1)
                          : std::string());
  }
  settings::Value::Object record;
  record.emplace_back(kDeleted, settings::Value(now));
  record.emplace_back(kFrom, settings::Value(std::move(from)));
  settings::Diagnostic why;
  if (!settings::state::write(folder + std::string(kRecord), settings::Value(std::move(record)),
                              why)) {
    base::logError("What is deleted was not recorded: %s", why.format().c_str());
    auto failure = errno ? lastError() : std::make_error_code(std::errc::io_error);
    ::rmdir(folder.c_str());
    return failure;
  }
  folder_ = std::move(folder);
  return {};
}

std::error_code Trashing::put(const std::string &path, std::string &held) {
  auto at = std::ranges::find(paths_, path);
  if (at == paths_.end()) {
    return std::make_error_code(std::errc::invalid_argument);
  }
  if (folder_.empty()) {
    if (auto error = begin(); error) {
      return error;
    }
  }
  auto own = join(folder_, std::to_string(at - paths_.begin()));
  if (::mkdir(own.c_str(), 0700) != 0) {
    return lastError();
  }
  auto target = join(own, leaf(path));
  if (::rename(path.c_str(), target.c_str()) != 0) {
    auto error = lastError();
    ::rmdir(own.c_str());
    return error;
  }
  held = std::move(target);
  return {};
}

std::vector<Trashed> trashed(const TrashPlaces &places) {
  std::vector<Trashed> found;
  for (const auto &place : places) {
    std::error_code error;
    for (fs::directory_iterator next(place.folder, error), end; !error && next != end;
         next.increment(error)) {
      auto path = next->path().string();
      if (!path.ends_with(kRecord)) {
        continue;
      }
      settings::Value record;
      bool missing = false;
      settings::Diagnostic why;
      if (!settings::state::read(path, record, missing, why)) {
        base::logWarning("A record in the Trash was not read: %s", why.format().c_str());
        continue;
      }
      const auto *deleted = record.find(kDeleted), *from = record.find(kFrom);
      if (!deleted || !deleted->isInteger() || !from || !from->isArray()) {
        continue;
      }
      auto folder = path.substr(0, path.size() - kRecord.size());
      for (size_t index = 0; index < from->asArray().size(); ++index) {
        const auto &was = from->asArray()[index];
        std::error_code none;
        fs::directory_iterator item(join(folder, std::to_string(index)), none);
        if (none || item == fs::directory_iterator() || !was.isString() || was.asString().empty()) {
          continue;
        }
        struct stat about = {};
        auto held = item->path().string();
        if (::lstat(held.c_str(), &about) != 0) {
          continue;
        }
        bool holds = S_ISDIR(about.st_mode);
        found.push_back({std::move(held), familiar(join(place.volume, was.asString())),
                         static_cast<uint64_t>(deleted->asInteger()), holds,
                         holds ? 0 : static_cast<uint64_t>(about.st_size)});
      }
    }
  }
  std::ranges::stable_sort(found, std::ranges::greater(), &Trashed::deleted);
  return found;
}

void leftTrash(const std::string &held) {
  auto own = parent(held), request = parent(own), place = parent(request);
  auto record = request + std::string(kRecord);
  // Only where a Trash keeps something: anywhere else the folders around it are a person's own.
  if ((leaf(place) != kOtherTrash && !within(place, kUserTrash)) ||
      ::access(record.c_str(), F_OK) != 0) {
    return;
  }
  // The item's own folder, then the request's with its record, and then a Trash holding nothing,
  // each of which stays while there is something in it.
  if (::rmdir(own.c_str()) == 0 && ::rmdir(request.c_str()) == 0) {
    ::unlink(record.c_str());
    ::rmdir(place.c_str());
  }
}
} // namespace desktop::ui::files
