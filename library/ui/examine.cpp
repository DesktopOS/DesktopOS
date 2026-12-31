#include "walk.h"
#include <algorithm>
#include <base/log.h>
#include <cerrno>
#include <chrono>
#include <climits>
#include <dlfcn.h>
#include <fcntl.h>
#include <keyboard.capnp.h>
#include <openssl/evp.h>
#include <sys/stat.h>
#include <ui/files/examine.h>
#include <ui/host.h>
#include <unistd.h>
#include <utility>
#include <window/window.h>

// Finding out what an info window says: what a path names, how much is in folders, and a file's
// SHA-256. See library/ui/files.md#info.
namespace desktop::ui::files {
namespace {
using Clock = std::chrono::steady_clock;

// How often what takes a while says how far it has come.
constexpr auto kToldEvery = std::chrono::milliseconds(100);

// How much of a file is read at a time.
constexpr size_t kRead = 1u << 20;

// What OpenSSL calculates a SHA-256 with. Its library is loaded with the first, since most windows
// never need it.
struct Hashing {
  decltype(&EVP_MD_CTX_new) make = nullptr;
  decltype(&EVP_MD_CTX_free) free = nullptr;
  decltype(&EVP_sha256) sha256 = nullptr;
  decltype(&EVP_DigestInit_ex) begin = nullptr;
  decltype(&EVP_DigestUpdate) add = nullptr;
  decltype(&EVP_DigestFinal_ex) finish = nullptr;

  static const Hashing *load() {
    static const auto loaded = [] {
      Hashing hashing;
      auto *library = ::dlopen("libcrypto.so", RTLD_NOW | RTLD_LOCAL);
      if (!library) {
        base::logError("The library that calculates checksums could not be loaded: %s.",
                       ::dlerror());
        return hashing;
      }
      auto find = [library](auto &function, const char *name) {
        function =
            reinterpret_cast<std::remove_reference_t<decltype(function)>>(::dlsym(library, name));
        return function != nullptr;
      };
      if (!find(hashing.make, "EVP_MD_CTX_new") || !find(hashing.free, "EVP_MD_CTX_free") ||
          !find(hashing.sha256, "EVP_sha256") || !find(hashing.begin, "EVP_DigestInit_ex") ||
          !find(hashing.add, "EVP_DigestUpdate") || !find(hashing.finish, "EVP_DigestFinal_ex")) {
        return Hashing();
      }
      return hashing;
    }();
    return loaded.finish ? &loaded : nullptr;
  }
};

Facts factsOf(const std::string &path) {
  Facts facts;
  struct stat about = {};
  if (::lstat(path.c_str(), &about) != 0) {
    return facts;
  }
  if (S_ISLNK(about.st_mode)) {
    char target[PATH_MAX];
    auto length = ::readlink(path.c_str(), target, sizeof(target));
    facts.target.assign(target, static_cast<size_t>(std::max<ssize_t>(length, 0)));
    if (::stat(path.c_str(), &about) != 0) {
      return facts;
    }
  }
  facts.there = true;
  facts.folder = S_ISDIR(about.st_mode);
  facts.size = facts.folder ? 0 : static_cast<uint64_t>(about.st_size);
  facts.allocated = facts.folder ? 0 : static_cast<uint64_t>(about.st_blocks) * 512;
  facts.modified = static_cast<uint64_t>(std::max<time_t>(about.st_mtime, 0));
  facts.mode = about.st_mode & 07777;
  facts.writable = ::access(path.c_str(), W_OK) == 0;
  return facts;
}

// Goes over folders, saying now and then how much there is so far.
Contents contentsOf(const std::vector<std::string> &paths, const Operations::Job &job,
                    const std::function<void(const Contents &)> &tell) {
  Contents contents;
  auto told = Clock::now();
  auto add = [&](uint64_t bytes, uint64_t allocated) {
    ++contents.files;
    contents.bytes += bytes;
    contents.allocated += allocated;
  };
  FolderWalk walk({.over = [&] { return job.canceled(); },
                   .entry =
                       [&](const std::string &, const ::DirectoryEntry::Reader &entry) {
                         if (entry.getKind() == ::Kind::DIRECTORY) {
                           ++contents.folders;
                           return true;
                         }
                         // A link is counted, but not what it leads to, which is elsewhere.
                         bool file = entry.getKind() == ::Kind::FILE;
                         add(file ? entry.getSize() : 0, file ? entry.getAllocated() : 0);
                         return false;
                       },
                   .read =
                       [&] {
                         if (tell && Clock::now() - told >= kToldEvery) {
                           told = Clock::now();
                           tell(contents);
                         }
                       },
                   .unread = [&] { ++contents.unread; }});
  bool opened = walk.open();
  for (const auto &path : paths) {
    struct stat about = {};
    if (job.canceled() || ::lstat(path.c_str(), &about) != 0) {
      continue;
    }
    if (!S_ISDIR(about.st_mode)) {
      bool file = S_ISREG(about.st_mode);
      add(file ? static_cast<uint64_t>(about.st_size) : 0,
          file ? static_cast<uint64_t>(about.st_blocks) * 512 : 0);
    } else if (opened) {
      walk.over(path);
    } else {
      ++contents.unread;
    }
  }
  contents.done = true;
  return contents;
}

Digest digestOf(const std::string &path, const Operations::Job &job,
                const std::function<void(const Digest &)> &tell) {
  Digest digest;
  digest.done = true;
  const auto *hashing = Hashing::load();
  if (!hashing) {
    return digest;
  }
  auto file = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (file < 0) {
    return digest;
  }
  std::unique_ptr<EVP_MD_CTX, decltype(hashing->free)> state(hashing->make(), hashing->free);
  bool okay = state && hashing->begin(state.get(), hashing->sha256(), nullptr) == 1;
  std::vector<char> buffer(kRead);
  for (auto told = Clock::now(); okay && !job.canceled();) {
    auto read = ::read(file, buffer.data(), buffer.size());
    if (read == 0) {
      break;
    }
    if (read < 0) {
      okay = errno == EINTR;
      continue;
    }
    okay = hashing->add(state.get(), buffer.data(), static_cast<size_t>(read)) == 1;
    digest.bytes += static_cast<uint64_t>(read);
    if (Clock::now() - told >= kToldEvery) {
      told = Clock::now();
      tell({.bytes = digest.bytes});
    }
  }
  ::close(file);
  unsigned char bytes[EVP_MAX_MD_SIZE];
  unsigned size = 0;
  if (okay && !job.canceled() && hashing->finish(state.get(), bytes, &size) == 1) {
    for (unsigned index = 0; index < size; ++index) {
      digest.sha256 += "0123456789abcdef"[bytes[index] >> 4];
      digest.sha256 += "0123456789abcdef"[bytes[index] & 15];
    }
  }
  return digest;
}
} // namespace

std::shared_ptr<Operations::Job> Operations::describe(std::string path,
                                                      std::function<void(Facts)> done) {
  auto found = std::make_shared<Facts>();
  return queue([path = std::move(path), found](Job &, Result &) { *found = factsOf(path); },
               [found, done = std::move(done)](const Result &) { done(std::move(*found)); });
}

std::shared_ptr<Operations::Job> Operations::contents(std::vector<std::string> paths,
                                                      std::function<void(Contents)> told) {
  return queue([paths = std::move(paths), told = telling(std::move(told))](
                   Job &job, Result &) { told(contentsOf(paths, job, told)); },
               {});
}

void Operations::measure(std::vector<std::string> folders,
                         std::function<void(std::map<std::string, uint64_t>)> done) {
  auto found = std::make_shared<std::map<std::string, uint64_t>>();
  queue(
      [folders = std::move(folders), found](Job &job, Result &) {
        for (const auto &folder : folders) {
          (*found)[folder] = contentsOf({folder}, job, {}).bytes;
        }
      },
      [found, done = std::move(done)](const Result &) { done(std::move(*found)); });
}

std::shared_ptr<Operations::Job> Operations::digest(std::string path,
                                                    std::function<void(Digest)> told) {
  return queue([path = std::move(path), told = telling(std::move(told))](
                   Job &job, Result &) { told(digestOf(path, job, told)); },
               {});
}

void Examiner::look(std::vector<std::string> paths, uint64_t request) {
  if (paths.size() == 1) {
    jobs_.push_back(operations_.describe(paths.front(), [this, request](Facts facts) {
      window_.described(request, std::move(facts));
      host_.invalidate();
    }));
  }
  jobs_.push_back(operations_.contents(std::move(paths), [this, request](Contents contents) {
    window_.measured(request, contents);
    host_.invalidate();
  }));
}

void Examiner::digest(std::string path, uint64_t request) {
  jobs_.push_back(operations_.digest(std::move(path), [this, request](Digest digest) {
    window_.digested(request, std::move(digest));
    host_.invalidate();
  }));
}

void Examiner::cancel() {
  for (const auto &job : std::exchange(jobs_, {})) {
    if (job) {
      job->cancel();
    }
  }
}

bool InfoWindow::accept(const window::Event &event) {
  if (!shown_ || event.kind != window::Input::kKey ||
      event.key != static_cast<uint16_t>(::Key::ESCAPE) ||
      event.keyAction == static_cast<uint8_t>(::KeyAction::RELEASE)) {
    return false;
  }
  close();
  return true;
}
} // namespace desktop::ui::files
