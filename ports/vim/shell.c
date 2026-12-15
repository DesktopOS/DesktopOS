// Running commands for Vim. tools/vim-port.py has os_unix.c include this in place of its
// mch_call_shell_fork(), so it uses that file's functions. Nothing forks here: a command is started
// with posix_spawn, and filters and system() pass their text in temporary files, which Vim does
// wherever it has no pipes to a child. See ports/vim/README.md#commands.
#include <spawn.h>
#include <sys/wait.h>

extern char **environ;

// Starts argv[0], looked for in PATH, with `input`, `output` and `error` as its streams, or this
// process's own where one is negative. Returns its ID, or -1.
static pid_t desktop_spawn(char **argv, int input, int output, int error) {
  char_u *path = NULL;
  if (!mch_can_exe((char_u *)argv[0], &path, TRUE)) {
    return -1;
  }

  pid_t pid = -1;
  const int streams[3] = {input, output, error};
  posix_spawn_file_actions_t actions;
  int failed = posix_spawn_file_actions_init(&actions);
  if (!failed) {
    for (int i = 0; (i < 3) && !failed; ++i) {
      if (streams[i] >= 0) {
        failed = posix_spawn_file_actions_adddup2(&actions, streams[i], i);
      }
    }
    if (!failed) {
      failed = posix_spawn(&pid, (char *)path, &actions, NULL, argv, environ);
    }
    posix_spawn_file_actions_destroy(&actions);
  }
  vim_free(path);
  return failed ? -1 : pid;
}

static volatile sig_atomic_t child_interrupted;
static volatile sig_atomic_t child_resized;

static void note_for_child(int signal) {
  if (signal == SIGINT) {
    child_interrupted = TRUE;
  } else {
    child_resized = TRUE;
  }
}

// Waits for a command to end, passing it the Ctrl-C and window changes that reach Vim meanwhile:
// the shell Vim runs in gives them to its own jobs' processes, and nothing gives them to what those
// start (services/terminal.md#interrupts-and-window-changes).
static void wait_for_child(pid_t pid, int *status) {
  // Without SA_RESTART, so that the wait returns for them. set_signals() puts Vim's handlers back.
  struct sigaction action;
  CLEAR_FIELD(action);
  sigemptyset(&action.sa_mask);
  action.sa_handler = note_for_child;
  child_interrupted = FALSE;
  child_resized = FALSE;
  sigaction(SIGINT, &action, NULL);
  sigaction(SIGWINCH, &action, NULL);

  while ((waitpid(pid, status, 0) == -1) && (errno == EINTR)) {
    if (child_interrupted) {
      child_interrupted = FALSE;
      kill(pid, SIGINT);
    }
    if (child_resized) {
      child_resized = FALSE;
      do_resize = TRUE;
      kill(pid, SIGWINCH);
    }
  }
}

static int mch_call_shell_fork(char_u *cmd, int options) {
  tmode_T tmode = cur_tmode;
  char **argv = NULL;
  char_u *shell = NULL;
  char_u *flags = NULL;
  int result = -1;

  out_flush();
  if (options & SHELL_COOKED) {
    settmode(TMODE_COOK);
  }
  if (tmode == TMODE_RAW) {
    cur_tmode = TMODE_UNKNOWN; // the command may change the mode, so it is set again after
  }

  if (unix_build_argv(cmd, &argv, &shell, &flags) == OK) {
    // A command whose messages are not wanted gets no streams to write them to, or to wait on.
    int null = (!show_shell_mess || (options & SHELL_EXPAND)) ? open("/dev/null", O_RDWR) : -1;
    pid_t pid = desktop_spawn(argv, null, null, null);
    if (null >= 0) {
      close(null);
    }

    if (pid == -1) {
      if (!emsg_silent) {
        msg_puts(_("\nCannot execute shell "));
        msg_outtrans(p_sh);
        msg_putchar('\n');
      }
    } else {
      int status = 0;
      catch_signals(SIG_IGN, SIG_ERR);
      wait_for_child(pid, &status);
      if (tmode == TMODE_RAW) {
        settmode(TMODE_RAW); // before set_signals(), so a Ctrl-C now is a key and not a signal
      }
      set_signals();

      if (!WIFEXITED(status)) {
        msg_puts(_("\nCommand terminated\n"));
      } else {
        result = WEXITSTATUS(status);
        if (result && !emsg_silent && !(options & SHELL_SILENT)) {
          msg_puts(_("\nshell returned "));
          msg_outnum((long)result);
          msg_putchar('\n');
        }
      }
    }
  }

  if ((tmode == TMODE_RAW) && (cur_tmode != TMODE_RAW)) {
    settmode(TMODE_RAW);
  }
  resettitle();
  vim_free(argv);
  vim_free(shell);
  vim_free(flags);
  return result;
}
