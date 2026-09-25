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

// The file-access half of this library, kept separate from face.cpp so the rasterizing half
// compiles for the build machine, as services/compositor separates compositor.cpp from the files
// beside it.
namespace desktop::font {
namespace {

// The installed fonts, on the read-only system volume beside the libraries and programs, so a
// mapping of one is shared by every process that opens it.
//
// One directory and no search path, since nothing installs fonts yet: the build lays down the files
// here.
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

  // MAP_PRIVATE, since nothing writes to a font and a private mapping that is never written shares
  // the file's pages. The descriptor can be closed once the mapping exists.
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
