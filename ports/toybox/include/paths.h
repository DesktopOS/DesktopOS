/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Well known paths, as toybox expects to find them
 *   toybox port
 **********************************************************/
#pragma once

// mlibc keeps this header behind its glibc option, which this system does not build. The names
// below are the ones toybox reaches for, pointed at where they are here rather than where they
// would be on a Unix: applications live on the system volume and the terminal is not in a
// namespace, so _PATH_DEVNULL names nothing that exists.
#define _PATH_DEFPATH "/Desktop/Apps"
#define _PATH_STDPATH "/Desktop/Apps"
#define _PATH_BSHELL "/Desktop/Apps/zsh"
#define _PATH_DEVNULL "/dev/null"
#define _PATH_TTY "/dev/console"
#define _PATH_CONSOLE "/dev/console"
#define _PATH_TMP "/tmp/"
