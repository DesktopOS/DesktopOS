#pragma once

// The BSD and glibc header of well-known paths, with the ones this system has: where programs
// are found, the user's shell, the devices in /dev (services/files.md#devices) and the temporary
// directory. mlibc has the header only in its glibc option, which this system does not build, and
// with Linux's paths. Those nothing here serves, such as /etc/shadow or /var/run/utmp, are left
// out, so a program using one fails to compile rather than looking where nothing is.
#define _PATH_DEFPATH "/Desktop/Tools:/Desktop/Apps"
#define _PATH_STDPATH "/Desktop/Tools:/Desktop/Apps"
#define _PATH_BSHELL "/Desktop/Tools/zsh"
#define _PATH_CONSOLE "/dev/console"
#define _PATH_DEVNULL "/dev/null"
#define _PATH_TTY "/dev/tty"

#define _PATH_DEV "/dev/"
#define _PATH_TMP "/tmp/"
