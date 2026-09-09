/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Where the interpreter starts
 *   Python port
 **********************************************************/
#include <Python.h>

// Upstream's Programs/python.c is one line -- Py_BytesMain -- and that line is the problem. It
// leaves the interpreter to work out where it is by walking upwards from the executable looking
// for landmarks: a lib/python3.14/os.py, a pyvenv.cfg, a build directory's Modules/Setup. That
// search is Python/frozen_modules/getpath.h, and every step of it is a stat() of something this
// system does not have. It would find nothing and then say so at length.
//
// So the answer is given rather than searched for. The standard library is one file at a known
// path -- a zip, read by CPython's own zipimport, which is why it can be a single sealed entry on
// a read-only volume instead of some thousands of them. See ports/python/README.md.

#ifndef DESKTOP_PYTHON_STDLIB
#error "DESKTOP_PYTHON_STDLIB names the standard library, and apps/meson.build passes it"
#endif

#ifndef DESKTOP_PYTHON_MODULES
#error "DESKTOP_PYTHON_MODULES names the extension modules, and apps/meson.build passes it"
#endif

#define WIDE_(text) L##text
#define WIDE(text) WIDE_(text)

int main(int argc, char **argv) {
  PyStatus status;
  PyConfig config;
  PyConfig_InitPythonConfig(&config);

  // Py_RunMain below is what reads -c, -m and a script name, so the arguments have to reach the
  // configuration rather than being interpreted here.
  config.parse_argv = 1;

  // /Desktop is sealed -- a digest of a volume that then changed would be a digest of nothing --
  // so there is nowhere beside a module to put its __pycache__, and asking would only produce a
  // failed write per import. The library is precompiled on the build machine instead.
  config.write_bytecode = 0;

  // Neither exists. There is no per-user site directory and nothing to put in one.
  config.user_site_directory = 0;

  // Said rather than searched for: with module_search_paths set, getpath does no walking.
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

  // The extension modules that are not in this image, as a directory rather than a zip: the import
  // system hands their path to dlopen, and only a file can be opened. See ports/python/modules.list
  // for which modules are here and library/loader.md for what opening one by path means.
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
