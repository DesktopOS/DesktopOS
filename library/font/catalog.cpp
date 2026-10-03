/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Finding a font
 *   Desktop Font Library
 **********************************************************/
#include <font/font.h>

#include <base/layers.h>
#include <base/log.h>
#include <cerrno>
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

// Where fonts are below each layer's root: /User/Fonts, then /Desktop/Fonts.
constexpr std::string_view kDirectory = "/Fonts/";
constexpr std::string_view kExtension = ".ttf";

// Maps a system font. /Desktop is sealed and cannot go away while the system runs, so mapping it
// shares the file's pages with every process that opens it.
void *mapFile(int file, size_t length) {
  // MAP_PRIVATE, since nothing writes to a font and a private mapping that is never written shares
  // the file's pages.
  auto *window = mmap(nullptr, length, PROT_READ, MAP_PRIVATE, file, 0);
  return (window == MAP_FAILED) ? nullptr : window;
}

// Copies a user font into memory of its own. The user volume can be removed, which revokes its
// file mappings (services/files.md), and a font file can be replaced or deleted, which changes or
// releases its pages; either would fault a process that is only drawing text. A font is small, so
// the copy costs little, but it is not shared between processes.
void *copyFile(int file, size_t length) {
  auto *window = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (window == MAP_FAILED) {
    return nullptr;
  }

  auto *bytes = static_cast<uint8_t *>(window);
  for (size_t done = 0; done < length;) {
    auto got = ::read(file, bytes + done, length - done);
    if (got <= 0) {
      munmap(window, length);
      return nullptr;
    }
    done += static_cast<size_t>(got);
  }

  mprotect(window, length, PROT_READ);
  return window;
}

} // namespace

Font::~Font() {
  if (bytes_.data != nullptr) {
    munmap(const_cast<uint8_t *>(bytes_.data), length_);
  }
}

std::unique_ptr<Font> Font::open(std::string_view name) {
  // A name is one file in a fonts directory. It can come from a person's settings, so a path in it
  // is refused rather than followed out of the directory.
  if (name.empty() || (name.find('/') != std::string_view::npos)) {
    desktop::base::logError("Font: \"%.*s\" does not name a font file.",
                            static_cast<int>(name.size()), name.data());
    return nullptr;
  }

  // The first layer with the file wins. Only a missing file moves on: one that is there but will
  // not open or read is reported rather than quietly replaced by the system's.
  for (const auto &root : base::kLayers) {
    std::string path(root.path);
    path.append(kDirectory);
    path.append(name);
    path.append(kExtension);

    auto file = ::open(path.c_str(), O_RDONLY);
    if (file < 0) {
      if ((errno == ENOENT) || (errno == ENOTDIR)) {
        continue;
      }
      desktop::base::logError("Font: %s could not be opened (errno %d).", path.c_str(), errno);
      return nullptr;
    }

    struct stat about = {};
    if (fstat(file, &about) != 0 || about.st_size <= 0) {
      desktop::base::logError("Font: %s could not be measured.", path.c_str());
      close(file);
      return nullptr;
    }

    auto length = static_cast<size_t>(about.st_size);
    auto *window =
        (root.layer == base::Layer::kSystem) ? mapFile(file, length) : copyFile(file, length);
    close(file);

    if (window == nullptr) {
      desktop::base::logError("Font: %s could not be read.", path.c_str());
      return nullptr;
    }

    desktop::base::logDebug("Font: %.*s is %s.", static_cast<int>(name.size()), name.data(),
                            path.c_str());
    Bytes bytes{static_cast<const uint8_t *>(window), length};
    return std::unique_ptr<Font>(new Font(bytes, length));
  }

  desktop::base::logError("Font: %.*s is in neither /User/Fonts nor /Desktop/Fonts.",
                          static_cast<int>(name.size()), name.data());
  return nullptr;
}
} // namespace desktop::font
