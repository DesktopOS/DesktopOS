#define SIGCOUNT 31

#include "zsh.mdh"

/**/
#define sigmsg(sig) ((sig) <= SIGCOUNT ? sig_msg[sig] : "unknown signal")
/**/
mod_export char *sig_msg[SIGCOUNT + 2] = {"done",
                                          "hangup",
                                          "interrupt",
                                          "quit",
                                          "illegal instruction",
                                          "trace trap",
                                          "abort",
                                          "bus error",
                                          "floating point exception",
                                          "killed",
                                          "user signal 1",
                                          "segmentation fault",
                                          "user signal 2",
                                          "broken pipe",
                                          "alarm",
                                          "terminated",
                                          "stack fault",
                                          "child status",
                                          "continued",
                                          "stopped",
                                          "tty stop",
                                          "tty input",
                                          "tty output",
                                          "urgent",
                                          "cpu limit",
                                          "file limit",
                                          "virtual alarm",
                                          "profile",
                                          "window change",
                                          "poll",
                                          "power failure",
                                          "system call",
                                          0};

/**/
char *sigs[SIGCOUNT + 4] = {"EXIT",  "HUP",  "INT",    "QUIT", "ILL",  "TRAP",   "ABRT",
                            "BUS",   "FPE",  "KILL",   "USR1", "SEGV", "USR2",   "PIPE",
                            "ALRM",  "TERM", "STKFLT", "CHLD", "CONT", "STOP",   "TSTP",
                            "TTIN",  "TTOU", "URG",    "XCPU", "XFSZ", "VTALRM", "PROF",
                            "WINCH", "POLL", "PWR",    "SYS",  "ZERR", "DEBUG",  0};
