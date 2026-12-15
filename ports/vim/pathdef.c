// Where Vim's files are installed, and what :version says of the build, in place of the
// auto/pathdef.c upstream's makefile writes.
#include "vim.h"

char_u *default_vim_dir = (char_u *)"/Desktop/Data/Vim";
char_u *default_vimruntime_dir = (char_u *)"/Desktop/Data/Vim";
char_u *all_cflags = (char_u *)"clang";
char_u *all_lflags = (char_u *)"lld";
char_u *compiled_user = (char_u *)"";
char_u *compiled_sys = (char_u *)"";
