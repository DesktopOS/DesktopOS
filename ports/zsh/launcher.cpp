#include "desktop.h"

#include <base/files.h>
#include <base/spawn.h>
#include <errno.h>
#include <fcntl.h>
#include <string>
#include <unistd.h>

// Starting a command for zsh, in place of the fork and exec upstream does.
//
// zsh calls this from the point of exec in what would have been the child, with its own descriptors
// already arranged as the child's would be: a redirection, or a pipe to the next stage, is applied
// to the shell's table, and put back once the command is started. So a child is given whatever
// descriptors 0, 1 and 2 are now. Everything after the launch is upstream's: the child is a process
// in zsh's job table, waited for, stopped and resumed through waitpid() and kill(). See
// ports/zsh/README.md.
namespace desktop {
namespace {

// A descriptor to give a child for one that is closed here, as `>&-` leaves it: /dev/null, so the
// child's writes are discarded rather than reaching the debug port, which is where a program with
// no stream writes. -1 for one that is open, which spawn passes on as it is.
int standIn(int descriptor) {
  if ((fcntl(descriptor, F_GETFD) != -1) || (errno != EBADF)) {
    return -1;
  }
  return open("/dev/null", O_RDWR);
}

size_t vectorLength(char *const values[]) {
  size_t count = 0;
  if (values) {
    while (values[count]) {
      ++count;
    }
  }
  return count;
}

} // namespace

extern "C" int desktop_zsh_here_descriptor(const char *bytes, size_t length) {
  const auto *files = base::fileOperations();
  if (!files || !files->openMemory) {
    return -1;
  }

  int descriptor = -1;
  return files->openMemory(bytes, length, &descriptor) ? -1 : descriptor;
}

extern "C" int desktop_zsh_spawn(const char *path, char *const arguments[],
                                 char *const environment[], int *error) {
  // findcmd's answer: absolute from a PATH search, and otherwise as typed, with a slash. A name
  // without one would be the Loader's to look up in /Desktop/Apps, so it is taken as relative.
  std::string name(path ? path : "");
  if (name.empty()) {
    *error = ENOENT;
    return -1;
  }
  if (name.find('/') == std::string::npos) {
    name = "./" + name;
  }

  int standIns[3] = {standIn(0), standIn(1), standIn(2)};

  base::SpawnRequest request;
  request.name = name.c_str();
  request.arguments = arguments;
  request.argumentCount = vectorLength(arguments);
  request.environment = environment;
  request.environmentCount = vectorLength(environment);
  request.input = standIns[0];
  request.output = standIns[1];
  request.error = standIns[2];

  uint64_t id = 0;
  *error = base::spawn(request, &id);
  for (auto descriptor : standIns) {
    if (descriptor >= 0) {
      (void)close(descriptor);
    }
  }
  return *error ? -1 : static_cast<int>(id);
}

} // namespace desktop
