#include "desktop.h"

// There is no ZLE in the minimal port, so terminal capabilities are queried only during the
// shell's conservative terminal setup. Reporting an unknown terminal selects its plain line mode.
int tgetent(char *buffer, const char *name) {
  (void)buffer;
  (void)name;
  return 0;
}

int tgetnum(char *name) {
  (void)name;
  return -1;
}

int tgetflag(char *name) {
  (void)name;
  return 0;
}

char *tgetstr(char *name, char **area) {
  (void)name;
  (void)area;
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
  (void)column;
  (void)row;
  return (char *)capability;
}
