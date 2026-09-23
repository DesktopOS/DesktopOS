/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Finding an icon set
 *   Desktop Drawing Library
 **********************************************************/
#include <drawing/icons.h>

#include <base/log.h>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

// The half of the icon support that touches a file, kept apart from icons.cpp so that the reading
// half compiles for the build machine -- the split library/font makes between catalog.cpp and
// face.cpp.
namespace desktop::drawing {
namespace {

// Where the system's icon sets are installed, beside its fonts on the sealed system volume, so a
// mapping of one is shared by everything that opens it.
constexpr const char *kDirectory = "/Desktop/Icons/";
constexpr const char *kExtension = ".icons";

} // namespace

std::unique_ptr<Icons> Icons::open(std::string_view name) {
  std::string path = kDirectory;
  path.append(name);
  path.append(kExtension);

  auto file = ::open(path.c_str(), O_RDONLY);
  if (file < 0) {
    desktop::base::logError("Icons: %s could not be opened.", path.c_str());
    return nullptr;
  }

  struct stat about = {};
  if (fstat(file, &about) != 0 || about.st_size <= 0) {
    desktop::base::logError("Icons: %s could not be measured.", path.c_str());
    close(file);
    return nullptr;
  }

  auto length = static_cast<size_t>(about.st_size);
  auto *window = mmap(nullptr, length, PROT_READ, MAP_PRIVATE, file, 0);
  close(file);

  if (window == MAP_FAILED) {
    desktop::base::logError("Icons: %s could not be mapped.", path.c_str());
    return nullptr;
  }

  std::unique_ptr<Icons> set(new Icons());
  set->mapping_ = window;
  set->mapped_ = length;
  set->bytes_ = {static_cast<const uint8_t *>(window), length};
  if (!set->check()) {
    desktop::base::logError("Icons: %s is not an icon set this library reads.", path.c_str());
    return nullptr;
  }
  return set;
}
} // namespace desktop::drawing
