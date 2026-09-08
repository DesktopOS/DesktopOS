/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   What subprocess starts a child with
 *   Python port
 **********************************************************/
#include <Python.h>

#include <base/spawn.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

// This replaces upstream's Modules/_posixsubprocess.c, which forks.
//
// It is the whole of what had to be written for subprocess to work, and that is the point of
// doing it here rather than anywhere else: CPython's own Lib/subprocess.py calls exactly one
// function to start a child on POSIX -- `_posixsubprocess.fork_exec` -- and everything above it,
// the pipes, the encoding, communicate(), the timeouts, Popen's whole interface, is written in
// Python on top of that one call. Supply it and the standard library works unmodified, with no
// patched copy of subprocess.py in the zip.
//
// The name and the signature are upstream's, down to the argument order, because subprocess.py is
// what calls it and subprocess.py is not ours. What differs is underneath: there is no fork here
// and no exec, so the child is *built* -- see services/loader/loader.capnp -- rather than being
// this process after a divide. library/base-cpp/spawn.cpp does that part.
//
// What that costs is written down in the guards below. Everything a caller can ask for that only
// means something between a fork and an exec is refused rather than ignored, because a
// subprocess whose preexec_fn silently did not run is worse than one that would not start.

extern "C" char **environ;

// A child is given channels, not descriptors, so the three below are the ones spawn() serves. -1
// means the child is handed the corresponding stream of this process's own, which is what
// subprocess passes when it was not asked for a pipe.
static int stream_of(int descriptor) { return (descriptor < 0) ? -1 : descriptor; }

// subprocess reports a failed start by reading the error pipe, which the child would have written
// to and which exec would then have closed. Nothing execs here, so this side writes it: the format
// is upstream's, "exception name:hex errno:description", and Lib/subprocess.py parses it back into
// the exception it raises.
static void report_failure(int errpipe_write, int error, const char *what) {
  char message[256];
  int length = snprintf(message, sizeof(message), "OSError:%x:%s", error, what);
  if ((length > 0) && (errpipe_write >= 0)) {
    (void)write(errpipe_write, message, (size_t)length);
  }
}

// argv and the environment, as spawn() wants them: an array of C strings that outlives the call.
// The Python objects are borrowed, so the bytes each holds are kept alive by `keep`.
static int strings_of(PyObject *sequence, PyObject *keep, const char ***into, size_t *count) {
  PyObject *fast = PySequence_Fast(sequence, "argument must be a sequence");
  if (!fast) {
    return -1;
  }

  Py_ssize_t size = PySequence_Fast_GET_SIZE(fast);
  const char **values = static_cast<const char **>(PyMem_Calloc((size_t)size + 1, sizeof(*values)));
  if (!values) {
    Py_DECREF(fast);
    PyErr_NoMemory();
    return -1;
  }

  for (Py_ssize_t index = 0; index < size; ++index) {
    PyObject *bytes = NULL;
    if (!PyUnicode_FSConverter(PySequence_Fast_GET_ITEM(fast, index), &bytes)) {
      PyMem_Free(values);
      Py_DECREF(fast);
      return -1;
    }

    if (PyList_Append(keep, bytes) < 0) {
      Py_DECREF(bytes);
      PyMem_Free(values);
      Py_DECREF(fast);
      return -1;
    }

    values[index] = PyBytes_AS_STRING(bytes);
    Py_DECREF(bytes);
  }

  Py_DECREF(fast);
  *into = values;
  *count = (size_t)size;
  return 0;
}

// A working directory is not something a process can be given here: there is no kernel record of
// one, only what the file library keeps, and a child reads its own from PWD in the environment --
// see the same reasoning in ports/zsh/launcher.cpp. So honouring cwd means rewriting that entry
// rather than passing it, and a child that ignores PWD ignores cwd.
static int environment_with_directory(PyObject *env_list, const char *directory, PyObject *keep,
                                      const char ***into, size_t *count) {
  PyObject *values = PyList_New(0);
  if (!values) {
    return -1;
  }

  if (env_list && (env_list != Py_None)) {
    PyObject *fast = PySequence_Fast(env_list, "env must be a sequence");
    if (!fast) {
      Py_DECREF(values);
      return -1;
    }
    for (Py_ssize_t index = 0; index < PySequence_Fast_GET_SIZE(fast); ++index) {
      if (PyList_Append(values, PySequence_Fast_GET_ITEM(fast, index)) < 0) {
        Py_DECREF(fast);
        Py_DECREF(values);
        return -1;
      }
    }
    Py_DECREF(fast);
  } else {
    for (char **entry = environ; entry && *entry; ++entry) {
      PyObject *text = PyBytes_FromString(*entry);
      if (!text || (PyList_Append(values, text) < 0)) {
        Py_XDECREF(text);
        Py_DECREF(values);
        return -1;
      }
      Py_DECREF(text);
    }
  }

  if (directory) {
    // Replaced rather than appended, because getenv answers with the first match.
    Py_ssize_t size = PyList_GET_SIZE(values);
    PyObject *replacement = PyBytes_FromFormat("PWD=%s", directory);
    if (!replacement) {
      Py_DECREF(values);
      return -1;
    }

    int done = 0;
    for (Py_ssize_t index = 0; index < size; ++index) {
      PyObject *bytes = NULL;
      if (!PyUnicode_FSConverter(PyList_GET_ITEM(values, index), &bytes)) {
        Py_DECREF(replacement);
        Py_DECREF(values);
        return -1;
      }
      int matches = !strncmp(PyBytes_AS_STRING(bytes), "PWD=", 4);
      Py_DECREF(bytes);
      if (matches) {
        Py_INCREF(replacement);
        PyList_SetItem(values, index, replacement);
        done = 1;
        break;
      }
    }

    if (!done && (PyList_Append(values, replacement) < 0)) {
      Py_DECREF(replacement);
      Py_DECREF(values);
      return -1;
    }
    Py_DECREF(replacement);
  }

  int result = strings_of(values, keep, into, count);
  Py_DECREF(values);
  return result;
}

static PyObject *fork_exec(PyObject *module, PyObject *args) {
  PyObject *process_args = NULL;
  PyObject *executable_list = NULL;
  int close_fds = 0;
  PyObject *fds_to_keep = NULL;
  PyObject *cwd_object = NULL;
  PyObject *env_list = NULL;
  int p2cread = -1, p2cwrite = -1, c2pread = -1, c2pwrite = -1, errread = -1, errwrite = -1;
  int errpipe_read = -1, errpipe_write = -1;
  int restore_signals = 0, call_setsid = 0;
  long pgid_to_set = -1;
  PyObject *gid_object = NULL;
  PyObject *extra_groups = NULL;
  PyObject *uid_object = NULL;
  int child_umask = -1;
  PyObject *preexec_fn = NULL;

  (void)module;
  if (!PyArg_ParseTuple(args, "OOpOOOiiiiiiiipplOOOiO:fork_exec", &process_args, &executable_list,
                        &close_fds, &fds_to_keep, &cwd_object, &env_list, &p2cread, &p2cwrite,
                        &c2pread, &c2pwrite, &errread, &errwrite, &errpipe_read, &errpipe_write,
                        &restore_signals, &call_setsid, &pgid_to_set, &gid_object, &extra_groups,
                        &uid_object, &child_umask, &preexec_fn)) {
    return NULL;
  }

  // Each of these lives between a fork and an exec, which is a moment that does not exist here.
  // Refused rather than ignored: a caller whose preexec_fn silently did not run, or whose child
  // is silently in the wrong session, is worse off than one that was told.
  if (preexec_fn && (preexec_fn != Py_None)) {
    PyErr_SetString(PyExc_NotImplementedError,
                    "preexec_fn needs a moment between fork and exec, and nothing here forks");
    return NULL;
  }
  if (call_setsid || (pgid_to_set > 0)) {
    PyErr_SetString(PyExc_NotImplementedError, "there are no sessions or process groups here");
    return NULL;
  }
  if ((gid_object && (gid_object != Py_None)) || (uid_object && (uid_object != Py_None)) ||
      (extra_groups && (extra_groups != Py_None))) {
    PyErr_SetString(PyExc_NotImplementedError, "there is one identity here and it is zero");
    return NULL;
  }

  PyObject *keep = PyList_New(0);
  if (!keep) {
    return NULL;
  }

  const char **argv = NULL;
  size_t argc = 0;
  if (strings_of(process_args, keep, &argv, &argc) < 0) {
    Py_DECREF(keep);
    return NULL;
  }

  const char *directory = NULL;
  PyObject *directory_bytes = NULL;
  if (cwd_object && (cwd_object != Py_None)) {
    if (!PyUnicode_FSConverter(cwd_object, &directory_bytes)) {
      PyMem_Free(argv);
      Py_DECREF(keep);
      return NULL;
    }
    directory = PyBytes_AS_STRING(directory_bytes);
  }

  const char **envp = NULL;
  size_t envc = 0;
  if (environment_with_directory(env_list, directory, keep, &envp, &envc) < 0) {
    Py_XDECREF(directory_bytes);
    PyMem_Free(argv);
    Py_DECREF(keep);
    return NULL;
  }

  // Each candidate in turn, which is what os._execvpe would have done inside the child. The
  // Loader resolves a bare name within /Desktop/Apps itself, so a name with no directory is
  // handed over as it stands rather than joined onto every entry of PATH here.
  PyObject *names = PySequence_Fast(executable_list, "executable list must be a sequence");
  if (!names) {
    PyMem_Free(envp);
    PyMem_Free(argv);
    Py_XDECREF(directory_bytes);
    Py_DECREF(keep);
    return NULL;
  }

  desktop::base::SpawnRequest request;
  request.arguments = argv;
  request.argumentCount = argc;
  request.environment = envp;
  request.environmentCount = envc;
  request.input = stream_of(p2cread);
  request.output = stream_of(c2pwrite);
  request.error = stream_of(errwrite);

  uint64_t id = 0;
  int error = ENOENT;
  for (Py_ssize_t index = 0; index < PySequence_Fast_GET_SIZE(names); ++index) {
    PyObject *bytes = NULL;
    if (!PyUnicode_FSConverter(PySequence_Fast_GET_ITEM(names, index), &bytes)) {
      error = EINVAL;
      break;
    }

    request.name = PyBytes_AS_STRING(bytes);
    // The interpreter lock is dropped across it: a launch is several round trips to two
    // services, and holding the lock through them would stop every other thread for the
    // length of a process start.
    Py_BEGIN_ALLOW_THREADS;
    error = desktop::base::spawn(request, &id);
    Py_END_ALLOW_THREADS;
    Py_DECREF(bytes);

    if (!error) {
      break;
    }
  }

  Py_DECREF(names);
  PyMem_Free(envp);
  PyMem_Free(argv);
  Py_XDECREF(directory_bytes);
  Py_DECREF(keep);

  if (error) {
    report_failure(errpipe_write, error, strerror(error));
    // The pipe carries the exception subprocess raises, so this answers with a pid it will
    // then wait for and discard. Upstream does the same: a child that failed to exec is still
    // a child that existed.
    return PyLong_FromLong(0);
  }

  return PyLong_FromUnsignedLongLong(id);
}

static PyMethodDef methods[] = {
    {"fork_exec", fork_exec, METH_VARARGS, "Start a program. See ports/python/_posixsubprocess.c."},
    {NULL, NULL, 0, NULL},
};

static PyModuleDef_Slot slots[] = {
    {Py_mod_multiple_interpreters, Py_MOD_PER_INTERPRETER_GIL_SUPPORTED},
    {0, NULL},
};

static struct PyModuleDef module = {
    PyModuleDef_HEAD_INIT, "_posixsubprocess", NULL, 0, methods, slots, NULL, NULL, NULL,
};

// extern "C" comes from PyMODINIT_FUNC itself when this is compiled as C++, which is what lets
// Modules/config.c -- which is C -- declare and name it.

PyMODINIT_FUNC PyInit__posixsubprocess(void) { return PyModuleDef_Init(&module); }
