#include "files.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace desktop::settings::files {
namespace {
// Creates the directories in a file's path, like `mkdir -p`. Nothing else creates the user layer's
// or a program's state directories, so the first save of each does. An existing directory is fine;
// any other failure is left for the open below to report, so one failure yields one diagnostic.
void ensureDirectories(const std::string &path) {
  for (size_t position = path.find('/', 1); position != std::string::npos;
       position = path.find('/', position + 1)) {
    ::mkdir(path.substr(0, position).c_str(), 0700);
  }
}
} // namespace

bool read(const std::string &path, std::string &text, bool &missing, Diagnostic &error) {
  missing = false;
  text.clear();
  if (path.empty()) {
    missing = true;
    return true;
  }
  const int descriptor = ::open(path.c_str(), O_RDONLY);
  if (descriptor < 0) {
    if (errno == ENOENT) {
      missing = true;
      return true;
    }
    error = {path, std::string("could not open: ") + std::strerror(errno)};
    return false;
  }

  char buffer[4096];
  while (true) {
    const auto count = ::read(descriptor, buffer, sizeof(buffer));
    if (count == 0) {
      break;
    }
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      error = {path, std::string("could not read: ") + std::strerror(errno)};
      ::close(descriptor);
      return false;
    }
    text.append(buffer, static_cast<size_t>(count));
  }
  if (::close(descriptor) != 0) {
    error = {path, std::string("could not close: ") + std::strerror(errno)};
    return false;
  }
  return true;
}

bool write(const std::string &path, std::string_view text, Diagnostic &error) {
  if (path.empty()) {
    error = {"", "no path was given"};
    return false;
  }
  ensureDirectories(path);

  // The temporary file is named for this process so two writers never share one. It is removed
  // before being created because a process that died between creating and renaming it leaves the
  // file behind, and a later process given the same ID would otherwise never be able to save.
  // O_EXCL still prevents clobbering a live writer.
  const auto temporary = path + ".tmp." + std::to_string(static_cast<long long>(::getpid()));
  ::unlink(temporary.c_str());
  const int descriptor = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (descriptor < 0) {
    error = {path, std::string("could not create a temporary file: ") + std::strerror(errno)};
    return false;
  }

  size_t written = 0;
  while (written < text.size()) {
    const auto count = ::write(descriptor, text.data() + written, text.size() - written);
    if (count <= 0) {
      if (count < 0 && errno == EINTR) {
        continue;
      }
      error = {path, std::string("could not write: ") + std::strerror(errno)};
      ::close(descriptor);
      ::unlink(temporary.c_str());
      return false;
    }
    written += static_cast<size_t>(count);
  }
  const bool synced = ::fsync(descriptor) == 0;
  const bool closed = ::close(descriptor) == 0;
  if (!synced || !closed) {
    error = {path, std::string("could not commit: ") + std::strerror(errno)};
    ::unlink(temporary.c_str());
    return false;
  }
  if (::rename(temporary.c_str(), path.c_str()) != 0) {
    error = {path, std::string("could not replace: ") + std::strerror(errno)};
    ::unlink(temporary.c_str());
    return false;
  }
  return true;
}

} // namespace desktop::settings::files
