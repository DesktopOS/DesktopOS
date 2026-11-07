/*
 * Copyright (C) 2026 Andrew Harper
 * SPDX-License-Identifier: MIT
 */

/* radeonsi's shader linker without libelf. The linker reads the ELF objects LLVM compiles shaders
 * to, and OpenCL's native binaries. This radeonsi has neither: it is built without LLVM, so ACO
 * compiles every shader to a raw binary (si_gfx_screen.c sets use_aco), and without an OpenCL
 * frontend. Nothing hands it an ELF object, so the linker refuses one, saying so, rather than
 * DesktopOS porting a libelf for code that cannot run. */

#include <string.h>

#include "ac_rtld.h"
#include "util/log.h"

bool ac_rtld_open(struct ac_rtld_binary *binary, struct ac_rtld_open_info i) {
  (void)i;
  memset(binary, 0, sizeof(*binary));
  mesa_loge("radeonsi: an ELF shader binary, which this build cannot link");
  return false;
}

void ac_rtld_close(struct ac_rtld_binary *binary) { (void)binary; }

bool ac_rtld_get_section_by_name(struct ac_rtld_binary *binary, const char *name, const char **data,
                                 size_t *nbytes) {
  (void)binary;
  (void)name;
  (void)data;
  (void)nbytes;
  return false;
}

bool ac_rtld_read_config(const struct ac_compiler_info *compiler_info,
                         struct ac_rtld_binary *binary, struct ac_shader_config *config) {
  (void)compiler_info;
  (void)binary;
  (void)config;
  return false;
}

int ac_rtld_upload(struct ac_rtld_upload_info *u) {
  (void)u;
  return -1;
}
