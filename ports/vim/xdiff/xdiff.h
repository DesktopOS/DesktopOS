// The line comparison Vim's diff mode and diff() call, in place of upstream's src/xdiff, which is
// LGPL. Vim's sources include it by this name and use these names; diff.cpp implements it. See
// ports/vim/README.md#what-is-left-out.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Text as one block: a file to compare, or a piece of the output.
typedef struct {
  char *ptr;
  long size;
} mmfile_t;
typedef mmfile_t mmbuffer_t;

// What xpparam_t's flags ask for. Whitespace is blanks, tabs and the line's end.
#define XDF_NEED_MINIMAL (1 << 0)             // the smallest diff, however long it takes
#define XDF_IGNORE_WHITESPACE (1 << 1)        // whitespace anywhere
#define XDF_IGNORE_WHITESPACE_CHANGE (1 << 2) // how much of it there is, and any at a line's end
#define XDF_IGNORE_WHITESPACE_AT_EOL (1 << 3) // any at a line's end
#define XDF_IGNORE_BLANK_LINES (1 << 4)       // changes that are only blank lines
#define XDF_PATIENCE_DIFF (1 << 5)            // match lines that occur once on each side first
#define XDF_HISTOGRAM_DIFF XDF_PATIENCE_DIFF  // upstream's extension of it, not told apart here
#define XDF_INDENT_HEURISTIC (1 << 6)         // prefer a change that starts where a block does

typedef struct {
  unsigned long flags;
} xpparam_t;

// One change: `oldCount` lines from `oldStart`, counted from zero, became `newCount` from
// `newStart`. A negative result stops the comparison, which then fails.
typedef int (*xdl_emit_hunk_consume_func_t)(long oldStart, long oldCount, long newStart,
                                            long newCount, void *priv);

typedef struct {
  // Unchanged lines to show on each side of a change. Changes closer than twice this are one.
  long ctxlen;
  // Called for each change, instead of writing a unified diff.
  xdl_emit_hunk_consume_func_t hunk_func;
} xdemitconf_t;

typedef struct {
  void *priv;
  // Takes the next line of the unified diff, as `count` pieces.
  int (*out_line)(void *priv, mmbuffer_t *pieces, int count);
} xdemitcb_t;

// Compares two files by line. Returns 0, or -1 when a callback failed.
int xdl_diff(mmfile_t *oldFile, mmfile_t *newFile, xpparam_t const *parameters,
             xdemitconf_t const *output, xdemitcb_t *callbacks);

#ifdef __cplusplus
}
#endif
