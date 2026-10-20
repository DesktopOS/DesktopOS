/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Where the interpreter starts
 *   Python port
 **********************************************************/
#include <Python.h>

// Upstream's Programs/python.c is one line, Py_BytesMain, which leaves the interpreter to locate
// itself by walking up from the executable looking for landmarks: lib/python3.15/os.py, pyvenv.cfg,
// or a build directory's Modules/Setup. That search (Python/frozen_modules/getpath.h) stats paths
// this system does not have, and would fail with a lengthy error.
//
// So the locations are given rather than searched for. The standard library is one file at a known
// path: a zip read by CPython's zipimport, so it can be a single sealed entry on a read-only volume
// instead of thousands. See ports/python/README.md.

#ifndef DESKTOP_PYTHON_STDLIB
#error "DESKTOP_PYTHON_STDLIB names the standard library, and apps/meson.build passes it"
#endif

#ifndef DESKTOP_PYTHON_MODULES
#error "DESKTOP_PYTHON_MODULES names the extension modules, and apps/meson.build passes it"
#endif

#define WIDE_(text) L##text
#define WIDE(text) WIDE_(text)

// In attention.cpp.
void desktop_python_attend(void);

int main(int argc, char **argv) {
  // The interpreter checks for signals between bytecodes, which suits handlers run on a thread of
  // their own: a loop that never blocks still raises KeyboardInterrupt. See
  // kernel/attention.md#the-c-library.
  desktop_python_attend();

  PyStatus status;
  PyConfig config;
  PyConfig_InitPythonConfig(&config);

  // Py_RunMain below handles -c, -m and script names, so the arguments go into the configuration
  // rather than being interpreted here.
  config.parse_argv = 1;

  // /Desktop is sealed, so there is nowhere beside a module to write __pycache__, and trying would
  // fail one write per import. The library is precompiled on the build machine instead.
  config.write_bytecode = 0;

  // Neither exists: there is no per-user site directory.
  config.user_site_directory = 0;

  // Given rather than searched for: with module_search_paths set, getpath does not walk.
  config.pathconfig_warnings = 0;

  status = PyConfig_SetBytesArgv(&config, argc, argv);
  if (PyStatus_Exception(status)) {
    goto failed;
  }

  status = PyConfig_SetBytesString(&config, &config.program_name, argv[0]);
  if (PyStatus_Exception(status)) {
    goto failed;
  }

  status = PyConfig_SetBytesString(&config, &config.home, PREFIX);
  if (PyStatus_Exception(status)) {
    goto failed;
  }

  config.module_search_paths_set = 1;
  status = PyWideStringList_Append(&config.module_search_paths, WIDE(DESKTOP_PYTHON_STDLIB));
  if (PyStatus_Exception(status)) {
    goto failed;
  }

  // The extension modules not built into this image, as a directory rather than a zip, since the
  // import system passes their path to dlopen and only a file can be opened. See
  // ports/python/modules.list for which modules are here, and library/loader.md for opening by
  // path.
  status = PyWideStringList_Append(&config.module_search_paths, WIDE(DESKTOP_PYTHON_MODULES));
  if (PyStatus_Exception(status)) {
    goto failed;
  }

  status = Py_InitializeFromConfig(&config);
  if (PyStatus_Exception(status)) {
    goto failed;
  }

  PyConfig_Clear(&config);
  return Py_RunMain();

failed:
  PyConfig_Clear(&config);
  if (PyStatus_IsExit(status)) {
    return status.exitcode;
  }
  Py_ExitStatusException(status);
  return 1;
}
