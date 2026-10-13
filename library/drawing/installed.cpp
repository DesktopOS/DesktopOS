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

// The file-access half of icon support, kept separate from icons.cpp so the parsing half compiles
// for the build machine, as library/font separates catalog.cpp from face.cpp.
namespace desktop::drawing {
namespace {

// The installed icon sets, beside the fonts on the read-only system volume, so a mapping of one is
// shared by every process that opens it.
constexpr const char *kDirectory = "/Desktop/Icons/";
constexpr const char *kExtension = ".icons";

} // namespace

std::unique_ptr<Icons> Icons::open(std::string_view name) {
  std::string path = kDirectory;
  path.append(name);
  path.append(kExtension);
  return openPath(path);
}

std::unique_ptr<Icons> Icons::openPath(std::string_view named) {
  std::string path(named);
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
    desktop::base::logError("Icons: %s is not a valid icon set.", path.c_str());
    return nullptr;
  }
  return set;
}
} // namespace desktop::drawing
