#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int desktop_zsh_launch(const char *path, char *const arguments[], char *const environment[],
                       int terminal);

// A descriptor a here-document is read from. Bytes and nothing else: no temporary file, no name
// and nothing to remove -- see openMemory in <base/files.h>. Negative on failure, as open() is.
int desktop_zsh_here_descriptor(const char *bytes, size_t length);

struct desktop_zsh_pipeline_stage {
  const char *path;
  char *const *arguments;

  // Whether this stage's standard error goes wherever its standard output goes, which is what
  // `2>&1` and `|&` both mean.
  int pipe_error;

  // Where this stage's three descriptors come from when neither the pipe nor the shell is what
  // they should be. Descriptors of the shell's, opened before any stage is launched and closed
  // after every stage has ended; -1 for a stage that redirects nothing.
  //
  // A pipeline stage cannot redirect the way a single command does, because the shell has not
  // become any of these processes and must not be left holding their descriptors.
  int input;
  int output;
  int error;
};

int desktop_zsh_launch_pipeline(const struct desktop_zsh_pipeline_stage *stages, size_t count,
                                char *const environment[], int statuses[], int terminal);

#ifdef __cplusplus
}
#endif
