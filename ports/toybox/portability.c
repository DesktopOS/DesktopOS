/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   The per-system half of toybox
 *   toybox port
 **********************************************************/
#include "toys.h"

// This replaces lib/portability.c, which every system needs its own of. Upstream's is a stack of
// #if branches over Linux, macOS, FreeBSD and Android, and DesktopOS is none of them: reaching the
// #else in that file lands on the Linux branch and its inotify, sys/statfs.h and /proc.
//
// What is here is what lib/portability.h and lib/lib.h declare, and no more. Several of them can
// only fail, and each says why rather than returning a plausible number -- a wrong answer about
// a device number or a file system type is one that shows up as a confusing line of output much
// later, where a failure shows up at once.

// There is no fork. Creating a process here means asking the Loader to load an image
// (services/loader/loader.capnp), which cannot copy a running one -- see ports/zsh/launcher.cpp
// for the shape that does work. toybox calls this only from xpopen_setup(), so a command that
// needs a child gets a diagnostic instead of a child.
pid_t xfork(void) { error_exit("no fork"); }

// getrandom() needs the GetEntropy sysdep, which is not implemented. The system does have an
// entropy source -- drivers/entropy.capnp, served by VirtioEntropy -- and reaching it means an
// executor and a Cap'n Proto client, which is above where a C library lives. Until that is
// wired up, refusing is the only honest answer: a caller of this is seeding something.
void xgetrandom(void *buf, unsigned buflen) { error_exit("no entropy source"); }

// No format mounted by DesktopOS carries extended attributes. An empty list is the truthful
// answer to preservation code asking what there is to copy; asking for or setting a named value
// is unsupported. These are Toybox portability functions rather than libc entry points.
ssize_t xattr_flist(int fd, char *list, size_t size) {
  (void)fd, (void)list, (void)size;
  return 0;
}

ssize_t xattr_fget(int fd, const char *name, void *value, size_t size) {
  (void)fd, (void)name, (void)value, (void)size;
  errno = ENOTSUP;
  return -1;
}

ssize_t xattr_fset(int fd, const char *name, const void *value, size_t size, int flags) {
  (void)fd, (void)name, (void)value, (void)size, (void)flags;
  errno = ENOTSUP;
  return -1;
}

// Watching a file for changes needs both a notification mechanism and a way to wait on more than
// one descriptor, and there is neither: no inotify, no kqueue, and poll() is ENOSYS. `tail -f`
// is the only caller.
struct xnotify *xnotify_init(int max) {
  struct xnotify *watch = xzalloc(sizeof(struct xnotify));

  watch->max = max;
  watch->paths = xmalloc(max * sizeof(char *));
  watch->fds = xmalloc(max * 2 * sizeof(int));

  return watch;
}

// Upstream spells this parameter `not`, which is a C++ alternative token -- clang-format reads it
// as an operator and mangles the declaration. Renamed here rather than excluded from formatting.
int xnotify_add(struct xnotify *watch, int fd, char *path) {
  if (watch->count == watch->max)
    error_exit("xnotify_add overflow");
  watch->fds[2 * watch->count] = fd;
  watch->paths[watch->count++] = path;

  return 0;
}

int xnotify_wait(struct xnotify *watch, char **path) { error_exit("no file change notification"); }

// A device number. Nothing here has one: stat() reports a kind and a size and leaves st_rdev
// zero, because a character device is reached by opening a service by name rather than by a
// number in a namespace. Both halves are zero for every file, which is what st_rdev holds.
int dev_minor(int dev) { return 0; }

int dev_major(int dev) { return 0; }

int dev_makedev(int major, int minor) { return 0; }

// What a mounted volume's format is called. `stat -f` asks; nothing fills in a struct statfs
// here, so it is asking about a structure statfs() refused to write.
char *fs_type_name(struct statfs *statfs) { return NULL; }

// The mount list. Volumes are mounted by the namespace (services/vfs) and are reachable by
// walking /Volumes, not by reading a table -- and there is no /proc or /etc/mtab to read one
// out of. A caller gets an empty list, which is the same shape as a system with nothing mounted.
struct mtab_list *xgetmountlist(char *path) { return NULL; }

int mountlist_istype(struct mtab_list *ml, char *typelist) { return 0; }

// The size of a block device, which a program cannot ask: a disk is reached over
// drivers/block.capnp by a driver holding the device channel, and a program holds files.
int get_block_device_size(int fd, unsigned long long *size) { return 0; }

// sendfile() moves bytes between two descriptors inside the kernel. Nothing here is inside the
// kernel -- a file is a mapping and a write is a message -- so use upstream's portable read/write
// path directly. A -1 return is a hard write failure to Toybox rather than a request to fall back.
long long sendfile_len(int in, int out, long long bytes, long long *consumed) {
  long long total = 0;

  if (consumed)
    *consumed = 0;
  while ((in >= 0) && (bytes != total)) {
    long long length = bytes - total;

    if ((bytes < 0) || (length > sizeof(libbuf)))
      length = sizeof(libbuf);
    errno = 0;
    length = read(in, libbuf, length);
    if ((length < 1) && (errno == EAGAIN))
      continue;
    if (length < 1)
      break;
    if (consumed)
      *consumed += length;
    if (writeall(out, libbuf, length) != length)
      return -1;
    total += length;
  }

  return total;
}

// Renaming is a write, and the file system is read-only. RENAME_EXCHANGE is the atomic swap
// Linux added; there is not even a plain rename() underneath it yet.
int rename_exchange(char *file1, char *file2) {
  errno = EROFS;

  return -1;
}

// Linux's execution domains. Only `setarch` wants one, and it is not built.
int personality(int persona) {
  errno = ENOSYS;

  return -1;
}

// The signals this system names. It is the POSIX set: the kernel delivers none of them yet, so
// what this table says is which names a program may write and read back, not which of them can
// ever arrive. Nothing beyond SIGCHLD terminates, which is the ordering xsignal_all_killers
// relies on -- see the note in upstream's copy of this table.
#define SIGNIFY(x) {SIG##x, #x}

static const struct signame signames[] = {
    {0, "0"},
    SIGNIFY(ABRT),
    SIGNIFY(ALRM),
    SIGNIFY(BUS),
    SIGNIFY(FPE),
    SIGNIFY(HUP),
    SIGNIFY(ILL),
    SIGNIFY(INT),
    SIGNIFY(KILL),
    SIGNIFY(PIPE),
    SIGNIFY(QUIT),
    SIGNIFY(SEGV),
    SIGNIFY(TERM),
    SIGNIFY(USR1),
    SIGNIFY(USR2),
    SIGNIFY(SYS),
    SIGNIFY(TRAP),
    SIGNIFY(VTALRM),
    SIGNIFY(XCPU),
    SIGNIFY(XFSZ),
    SIGNIFY(PROF),
    SIGNIFY(IO),

    // Below here nothing terminates by default.
    SIGNIFY(CHLD),
    SIGNIFY(CONT),
    SIGNIFY(STOP),
    SIGNIFY(TSTP),
    SIGNIFY(TTIN),
    SIGNIFY(TTOU),
    SIGNIFY(URG),
    SIGNIFY(WINCH),
};

#undef SIGNIFY

void xsignal_all_killers(void *handler) {
  int i;

  for (i = 1; signames[i].num != SIGCHLD; i++)
    if (signames[i].num != SIGKILL)
      xsignal(signames[i].num, handler);
}

int sig_to_num(char *sigstr) {
  int i, offset;
  char *s;

  offset = estrtol(sigstr, &s, 10);
  if (!errno && !*s)
    return offset;

  if (!strncasecmp(sigstr, "sig", 3))
    sigstr += 3;
  for (i = 0; i < ARRAY_LEN(signames); i++)
    if (!strcasecmp(sigstr, signames[i].name))
      return signames[i].num;

  return -1;
}

char *num_to_sig(int sig) {
  int i;

  for (i = 0; i < ARRAY_LEN(signames); i++)
    if (signames[i].num == sig)
      return signames[i].name;

  return NULL;
}
