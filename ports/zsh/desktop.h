#pragma once

// Included ahead of every zsh source, so before zsh_system.h chooses the C library's feature
// macros: nothing here may include a header that settles them, as <sys/types.h> would.
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Starts `path` with the shell's descriptors 0, 1 and 2 as they are now, in place of the fork and
// exec upstream does, and returns its process ID, a pid_t, which waitpid() and kill() take. -1,
// with an errno in `error`, if the Loader would not start it. See launcher.cpp.
int desktop_zsh_spawn(const char *path, char *const arguments[], char *const environment[],
                      int *error);

// A descriptor a here-document is read from. Bytes and nothing else: no temporary file, no name
// and nothing to remove -- see openMemory in <base/files.h>. Negative on failure, as open() is.
int desktop_zsh_here_descriptor(const char *bytes, size_t length);

#ifdef __cplusplus
}
#endif
