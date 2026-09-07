/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Finding a font
 *   Desktop Font Library
 **********************************************************/
#include <font/font.h>

#include <base/log.h>
#include <fcntl.h>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

// The half of this library that touches a file, kept apart from face.cpp so that the rasterizing
// half compiles for the build machine. That is the split services/compositor makes between
// compositor.cpp and the four files beside it, and for the same reason.
namespace desktop::font {
namespace {

// Where the system's fonts are installed, which is beside its libraries and its programs on the
// system volume. Read-only and sealed, so a mapping of one is shared by everything that opens it.
//
// One directory and no search path. A path is a thing to configure, and there is nothing yet that
// installs a font: the four files here are laid down by the build.
constexpr const char *kDirectory = "/Desktop/Fonts/";
constexpr const char *kExtension = ".ttf";

} // namespace

Font::~Font() {
  if (bytes_.data != nullptr) {
    munmap(const_cast<uint8_t *>(bytes_.data), length_);
  }
}

std::unique_ptr<Font> Font::open(std::string_view name) {
  std::string path = kDirectory;
  path.append(name);
  path.append(kExtension);

  auto file = ::open(path.c_str(), O_RDONLY);
  if (file < 0) {
    desktop::base::logError("Font: %s could not be opened.", path.c_str());
    return nullptr;
  }

  struct stat about = {};
  if (fstat(file, &about) != 0 || about.st_size <= 0) {
    desktop::base::logError("Font: %s could not be measured.", path.c_str());
    close(file);
    return nullptr;
  }

  auto length = static_cast<size_t>(about.st_size);

  // MAP_PRIVATE and not MAP_SHARED, because nothing writes to a font and a private mapping of a
  // file that is never written is the file's own pages until somebody does. The descriptor is not
  // needed once the mapping exists: what holds the file open is the mapping.
  auto *window = mmap(nullptr, length, PROT_READ, MAP_PRIVATE, file, 0);
  close(file);

  if (window == MAP_FAILED) {
    desktop::base::logError("Font: %s could not be mapped.", path.c_str());
    return nullptr;
  }

  Bytes bytes{static_cast<const uint8_t *>(window), length};
  return std::unique_ptr<Font>(new Font(bytes, length));
}
} // namespace desktop::font
