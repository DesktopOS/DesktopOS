#include "desktop.h"

#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>

// The terminal this system has, described to the shell that draws on it.
//
// Nothing here reads a terminfo database, and there is nothing to read: the console understands
// the sequences in services/terminal.md and no others, so the capability set and the screen's
// parser are two halves of one decision. That is why this is a table rather than a lookup.
//
// Everything is unparameterised on purpose. A termcap that answers "LE" or "ch" is one whose
// caller reaches for tgoto and its %-substitutions; without them zsh moves the cursor by repeating
// the single-step capability, which costs a few more bytes down a channel that is already local
// and saves implementing a language nothing else here speaks.
struct capability {
  const char *name;
  const char *value;
};

static const struct capability kStrings[] = {
    {"cl", "\33[H\33[2J"}, // Clear the screen and go home.
    {"ce", "\33[K"},       // Clear to the end of the line.
    {"cd", "\33[J"},       // Clear to the end of the display.
    {"up", "\33[A"},       // Cursor up, which is what keeps ZLE off single line mode.
    {"do", "\33[B"},       // Cursor down.
    {"nd", "\33[C"},       // Cursor right.
    {"le", "\b"},          // Cursor left, which the screen moves without erasing.
    {"bc", "\b"},          {"ku", "\33[A"}, // And the four keys that send what the four motions
                                            // are.
    {"kd", "\33[B"},       {"kl", "\33[D"}, {"kr", "\33[C"},
};

// The name the shell has to be told to ask for. TERM is set to this by whoever starts a shell on
// the console; anything else is a terminal this cannot describe, and saying so is what keeps a
// captured stream in a test on the plain reader.
static const char kTerminal[] = "desktop";

static int windowSize(int *columns, int *rows) {
  struct winsize window;
  for (int descriptor = 0; descriptor < 3; ++descriptor) {
    if (!ioctl(descriptor, TIOCGWINSZ, &window) && window.ws_col && window.ws_row) {
      *columns = window.ws_col;
      *rows = window.ws_row;
      return 1;
    }
  }

  return 0;
}

int tgetent(char *buffer, const char *name) {
  (void)buffer;
  return (name && !strcmp(name, kTerminal)) ? 1 : 0;
}

int tgetnum(char *name) {
  int columns = 0;
  int rows = 0;
  if (!windowSize(&columns, &rows)) {
    return -1;
  }

  if (!strcmp(name, "co")) {
    return columns;
  }
  if (!strcmp(name, "li")) {
    return rows;
  }
  return -1;
}

int tgetflag(char *name) {
  // The screen wraps a character written in the last column, and a backspace from the first column
  // moves to the end of the line above. Both are true of services/console/console.cpp, and a shell
  // told otherwise would leave a column unused and redraw a wrapped line from the wrong place.
  return !strcmp(name, "am") || !strcmp(name, "bw");
}

char *tgetstr(char *name, char **area) {
  (void)area;
  for (unsigned index = 0; index < sizeof(kStrings) / sizeof(kStrings[0]); ++index) {
    if (!strcmp(name, kStrings[index].name)) {
      return (char *)kStrings[index].value;
    }
  }

  return 0;
}

int tputs(const char *text, int affected, int (*output)(int)) {
  (void)affected;
  while (text && *text) {
    output(*text++);
  }
  return 0;
}

char *tgoto(const char *capability, int column, int row) {
  // Nothing above is parameterised, so nothing reaches this with anything to substitute.
  (void)column;
  (void)row;
  return (char *)capability;
}
