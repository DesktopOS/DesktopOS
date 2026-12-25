/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   ls's files as a table
 *   toybox port
 **********************************************************/
#pragma once
#include <sys/stat.h>

// What ls writes in a Terminal that draws tables: the files it lists, as a table of them and the
// text of one to a line (library/description/README.md#commands-output). ls.c's replacements in
// tools/toybox-port.py call these.
#ifdef __cplusplus
extern "C" {
#endif

struct file_table;

// One file ls lists. Strings are copied; `target`, what a symbolic link names, may be null.
struct table_file {
  const char *path; // From the working directory, or absolute.
  const char *name;
  const char *target;
  const char *size;
  const char *mode;
  const char *owner;
  const char *group;
  const struct stat *status; // Null where it could not be read.
};

// Whether standard output is a Terminal that draws tables.
int file_table_wanted(void);

// An empty table, or null: with `details` of what `ls -l` lists, and otherwise of names, sizes and
// times. `when` titles the times. `sorted` names the column the files are given in the order of,
// "name", "size" or "time", or is empty.
struct file_table *file_table_create(int details, const char *when, const char *sorted,
                                     int descending);

void file_table_add(struct file_table *table, const struct table_file *file);

// Writes the table, and frees it. Whether it was written: one of too many files is not.
int file_table_write(struct file_table *table);

#ifdef __cplusplus
}
#endif
