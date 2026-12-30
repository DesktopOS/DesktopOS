/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The per-system half of toybox
 *   toybox port
 **********************************************************/
#include "toys.h"
#include "watch.h"
#include <spawn.h>
#include <sys/exchange.h>

// Replaces lib/portability.c, which each system needs its own version of. Upstream's is a series of
// #if branches for Linux, macOS, FreeBSD and Android, and DesktopOS is none of them: its #else
// falls into the Linux branch, with inotify, sys/statfs.h and /proc.
//
// This defines what lib/portability.h and lib/lib.h declare, and nothing more. Several functions
// can only fail, and each explains why rather than returning a plausible value, since a wrong
// device number or file system type surfaces much later as confusing output, while a failure
// surfaces immediately.

// There is no fork. Creating a process means asking the Loader to load an image
// (services/loader/loader.capnp), which cannot copy a running one. Upstream calls this only where
// CFG_TOYBOX_FORK is set, which the miniconfig's CONFIG_TOYBOX_FORCE_NOMMU turns off, so nothing
// built reaches it.
pid_t xfork(void) { error_exit("no fork"); }

// Starts FILE with ARGV and ENVP, returning posix_spawnp()'s error. A toybox command runs in a new
// toybox, as upstream's xexec() would run it in the forked child: the multicall binary dispatches
// on argv[0]. Any other name, or one with a path, is the Loader's to resolve.
int spawn_command(pid_t *pid, const posix_spawn_file_actions_t *actions, char *file, char **argv,
                  char **envp) {
  struct toy_list *which =
      (CFG_TOYBOX && !CFG_TOYBOX_NORECURSE && !strchr(file, '/')) ? toy_find(file) : 0;

  return posix_spawnp(pid, (which && !(which->flags & TOYFLAG_NOFORK)) ? "toybox" : file, actions,
                      0, argv, envp);
}

// Upstream's lib/xwrap.c forks or vforks, rearranges descriptors in the child and execs. This
// starts the child with posix_spawn instead, describing the same descriptors as file actions;
// tools/toybox-port.py removes upstream's definition. It returns 0, with a message, when the child
// cannot be started, which waits as a child that exited with 127: waitpid(0) is ECHILD here, and
// xwaitpid() starts from 127.
//
// No argv restarts the current command in the child, which upstream's own build for a system
// without fork does by running the binary again with its arguments and the high bit of the first
// byte set. main() clears the bit and leaves toys.stacktop null, which tells the command it is the
// child; the miniconfig's CONFIG_TOYBOX_FORCE_NOMMU builds that check in. cpio -p, tar reading a
// compressed stream it cannot seek back in, and xvdaemon() use it.
//
// A callback runs code in the child before it starts the command, which needs a copy of this
// process, so it is refused. No built command passes one: timeout's, the only one, is rewritten
// away (TIMEOUT_CHILD in tools/toybox-port.py).
pid_t xpopen_setup(char **argv, int *pipes, void (*callback)(char **argv)) {
  posix_spawn_file_actions_t actions;
  int made[4] = {-1, -1, -1, -1}, error;
  pid_t pid = 0;

  if (callback)
    error_exit("%s needs a forked child", toys.which->name);

  posix_spawn_file_actions_init(&actions);
  if (pipes) {
    int in = pipes[0], out = pipes[1];

    // -1 asks for a pipe: its read end becomes the child's input, or its write end the output.
    if (in == -1)
      xpipe(made), in = made[0];
    if (out == -1)
      xpipe(made + 2), out = made[3];

    // Upstream redirects input first, after copying descriptor zero for an output that names it.
    // Actions apply in order, so here that output's action goes first instead.
    if (!out)
      posix_spawn_file_actions_adddup2(&actions, 0, 1);
    if (in)
      posix_spawn_file_actions_adddup2(&actions, in, 0);
    if (out && (out != 1))
      posix_spawn_file_actions_adddup2(&actions, out, 1);
  }

  if (argv)
    error = spawn_command(&pid, &actions, *argv, argv, environ);
  else {
    // The arguments are copied into the request, so the bit is cleared again at once.
    **toys.argv |= 0x80;
    error = posix_spawnp(&pid, "toybox", &actions, 0, toys.argv, environ);
    **toys.argv &= 0x7f;
  }
  posix_spawn_file_actions_destroy(&actions);
  if (error) {
    errno = error;
    perror_msg("exec %s", argv ? *argv : "toybox");
    pid = 0;
  }

  // The child's ends are its own now, or nobody's if it did not start, which the other ends then
  // read as end of file.
  if (made[0] != -1)
    close(made[0]), pipes[0] = made[1];
  if (made[2] != -1)
    close(made[3]), pipes[1] = made[2];

  return pid;
}

// getentropy() is limited to 256 bytes per call. Each chunk comes from the kernel's generator; see
// kernel/random.md.
void xgetrandom(void *buf, unsigned buflen) {
  while (buflen) {
    unsigned count = buflen > 256 ? 256 : buflen;

    if (getentropy(buf, count))
      perror_exit("getentropy");
    buf = (char *)buf + count;
    buflen -= count;
  }
}

// No format DesktopOS mounts supports extended attributes. An empty list is the correct answer to
// code asking what to preserve; reading or setting a named value is unsupported. These are toybox
// portability functions, not libc entry points.
ssize_t xattr_flist(int fd, char *list, size_t size) {
  (void)fd, (void)list, (void)size;
  return 0;
}

ssize_t xattr_get(const char *path, const char *name, void *value, size_t size) {
  (void)path, (void)name, (void)value, (void)size;
  errno = ENOTSUP;
  return -1;
}

ssize_t xattr_lget(const char *path, const char *name, void *value, size_t size) {
  (void)path, (void)name, (void)value, (void)size;
  errno = ENOTSUP;
  return -1;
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

// Upstream follows files with inotify or kqueue, which this system does not have; `tail -f` is the
// only caller. Here each regular file is followed by its path with Directory.watch, through
// watch.cpp, so it is reported once its directory reports its name: a write once its pages are
// written back, which closing or syncing the file does at once and the file system's writeback
// timer does within about five seconds (services/files.md#watching-directories).
//
// Anything else, such as a pipe or the terminal, is not followed, as POSIX has `tail -f` ignore a
// pipe on standard input, and with nothing left to follow `tail -f` ends once it has printed the
// tail. A watch is placed on the file's resolved path, so a file renamed away is no longer
// followed, unlike upstream's.
//
// `fds` pairs each followed path's index in the set with its descriptor, as upstream's inotify
// branch pairs a watch descriptor with it. The xnotify is the first member of a struct holding the
// set, so the functions below find the set from the pointer upstream passes back.
struct followed {
  struct xnotify not;
  struct file_watch *watch;
};

struct xnotify *xnotify_init(int max) {
  struct followed *followed = xzalloc(sizeof(struct followed));

  if (!(followed->watch = file_watch_create()))
    perror_exit("xnotify_init");
  followed->not.max = max;
  followed->not.paths = xmalloc(max * sizeof(char *));
  followed->not.fds = xmalloc(max * 2 * sizeof(int));

  return &followed->not;
}

// Upstream names this parameter `not`, a C++ alternative token that clang-format parses as an
// operator and mangles. Renamed here rather than excluded from formatting.
int xnotify_add(struct xnotify *watch, int fd, char *path) {
  struct followed *followed = (struct followed *)watch;
  struct stat described;
  char *resolved;
  int index;

  if (watch->count == watch->max)
    error_exit("xnotify_add overflow");
  if (fstat(fd, &described) || !S_ISREG(described.st_mode))
    return 0;
  if (!(resolved = realpath(path, 0)) ||
      ((index = file_watch_add(followed->watch, resolved)) == -1))
    perror_exit("xnotify_add failed on %s", path);
  free(resolved);

  watch->fds[2 * watch->count] = index;
  watch->fds[2 * watch->count + 1] = fd;
  watch->paths[watch->count++] = path;

  return 0;
}

int xnotify_wait(struct xnotify *watch, char **path) {
  struct followed *followed = (struct followed *)watch;
  int index, i;

  if (!watch->count)
    xexit();
  for (;;) {
    index = file_watch_wait(followed->watch);
    for (i = 0; i < watch->count; i++)
      if (watch->fds[2 * i] == index) {
        *path = watch->paths[i];

        return watch->fds[2 * i + 1];
      }
  }
}

// A device number. Nothing here has one: stat() reports a kind and a size and leaves st_rdev zero,
// since devices are reached by opening a service by name, not by number. Both halves are zero for
// every file, matching st_rdev.
int dev_minor(int dev) { return 0; }

int dev_major(int dev) { return 0; }

int dev_makedev(int major, int minor) { return 0; }

// A mounted volume's format name, requested by `stat -f`. Nothing fills in a struct statfs here, so
// this describes a structure statfs() did not fill.
char *fs_type_name(struct statfs *statfs) { return NULL; }

// The mount list, from /etc/mtab, which PosixFs writes from the namespace's mount table in the
// format of Linux's /proc/mounts (services/files.md#settings-files). mlibc's getmntent() is in its
// Linux option, which is not built, so the lines are read here. A path names another file in that
// format, as /etc/fstab would be; there is none, so the list is empty.
struct mtab_list *xgetmountlist(char *path) {
  struct mtab_list *mtlist = 0, *mt;
  char line[1024], device[256], dir[256], type[64], opts[256];
  FILE *fp = fopen(path ? path : "/etc/mtab", "r");

  if (!fp)
    return 0;
  while (fgets(line, sizeof(line), fp)) {
    if (sscanf(line, "%255s %255s %63s %255s", device, dir, type, opts) != 4)
      continue;

    mt = xzalloc(sizeof(struct mtab_list) + strlen(device) + strlen(dir) + strlen(type) +
                 strlen(opts) + 4);
    dlist_add_nomalloc((void *)&mtlist, (void *)mt);
    mt->dir = stpcpy(mt->type, type) + 1;
    mt->device = stpcpy(mt->dir, dir) + 1;
    mt->opts = stpcpy(mt->device, device) + 1;
    strcpy(mt->opts, opts);
    octal_deslash(mt->dir);
    octal_deslash(mt->device);

    // As upstream, details only for the mounts themselves, not for a list of mounts to make.
    if (!path) {
      stat(mt->dir, &mt->stat);
      statvfs(mt->dir, &mt->statvfs);
    }
  }
  fclose(fp);

  return mtlist;
}

int mountlist_istype(struct mtab_list *ml, char *typelist) { return 0; }

// The size of a block device, which programs cannot query: disks are reached over
// drivers/block.capnp by the driver holding the device channel, and programs hold files.
int get_block_device_size(int fd, unsigned long long *size) { return 0; }

// How much copy_file_range() is asked for at a time, between which Control-C is taken.
#define COPIED_AT_ONCE (16 * 1024 * 1024)

// sendfile() copies between two descriptors inside the kernel. Here files are mappings and writes
// are messages, so upstream's portable read/write path is used, after one try at a clone: a whole
// file copied from its start into an empty one, as cp does, shares its blocks where the volume can
// (fclone(), services/files.md#clones), with both descriptors left at the end of what was copied.
// Files the file system copies itself, as a share's server does, are copied that way, as upstream
// does (copy_file_range(), services/files.md#copying-within-a-file-system).
// A -1 return is a hard write failure to toybox, not a request to fall back.
long long sendfile_len(int in, int out, long long bytes, long long *consumed) {
  long long total = 0;
  struct stat from, to;
  int regular = (in >= 0) && !fstat(in, &from) && !fstat(out, &to) && S_ISREG(from.st_mode) &&
                S_ISREG(to.st_mode);

  if (consumed)
    *consumed = 0;
  if (regular && (bytes < 0) && !to.st_size && !lseek(in, 0, SEEK_CUR) &&
      !lseek(out, 0, SEEK_CUR) && !fclone(out, in)) {
    lseek(in, from.st_size, SEEK_SET);
    lseek(out, from.st_size, SEEK_SET);
    if (consumed)
      *consumed = from.st_size;

    return from.st_size;
  }

  // Whatever it leaves, because it cannot or at the end of the file, is read and written below.
  while (regular && (bytes != total)) {
    long long length = bytes - total;

    if ((bytes < 0) || (length > COPIED_AT_ONCE))
      length = COPIED_AT_ONCE;
    length = copy_file_range(in, 0, out, 0, length, 0);
    if (length < 1)
      break;
    if (consumed)
      *consumed += length;
    total += length;
  }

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

// Atomic name exchange is unsupported; this stub returns EROFS.
int rename_exchange(char *file1, char *file2) {
  errno = EROFS;

  return -1;
}

// Linux execution domains. Only `setarch` uses one, and it is not built.
int personality(int persona) {
  errno = ENOSYS;

  return -1;
}

// Signal-name table used by Toybox. Entries after SIGCHLD must remain nonterminating
// for upstream xsignal_all_killers. Names do not imply kernel signal delivery.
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
