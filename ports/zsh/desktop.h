#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int desktop_zsh_launch(const char *path, char *const arguments[], char *const environment[]);

// A descriptor a here-document is read from. Bytes and nothing else: no temporary file, no name
// and nothing to remove -- see openMemory in <base/files.h>. Negative on failure, as open() is.
int desktop_zsh_here_descriptor(const char *bytes, size_t length);

struct desktop_zsh_pipeline_stage {
  const char *path;
  char *const *arguments;
  int pipe_error;
};

int desktop_zsh_launch_pipeline(const struct desktop_zsh_pipeline_stage *stages, size_t count,
                                char *const environment[], int statuses[]);

#ifdef __cplusplus
}
#endif
