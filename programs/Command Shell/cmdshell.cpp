/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Command-line Shell
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
#include <string.h>
using namespace Desktop;

int main() {
  Device *c = (Device *)Open("/System/Devices/Console");
  Object *k = Open("/System/Devices/Keyboard");

  char *buf = new char[256];
  char *buf2 = new char[1024];
  bool quote, escape;
  int i, x, y, wait = WAIT;
  char **args = new char *[256];

  while (true) {
    GetCurrentDirectory(buf);
    c->Write(buf);
    c->Write(">");
    k->Read(buf, 256);
    if (buf[0] == 'c' && buf[1] == 'd' && buf[2] == ' ') {
      Status err = ChangeDirectory(buf + 3);
      if (err == STATUS_NOT_FOUND)
        c->Write("The specified directory could not be found.\n\n");
      if (err == NOT_A_DIRECTORY)
        c->Write("Not a directory\n\n");
    } else if (!strcmp("clear", buf)) {
      c->Control(CONSOLE_SET_COLOR, White);
      c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
      c->Control(CONSOLE_CLEAR_SCREEN);
    } else if (!strcmp("exit", buf))
      return 0;
    else if (buf[0] != 0) {
      quote = false;
      escape = false;
      wait = WAIT;
      CopyString(buf2, "/Boot Disk/Desktop/Utilities/", 1024);
      i = 0, x = 0, y = 0;
      if (buf[StringLength(buf) - 1] == '&')
        wait = 0;
      char *arg1 = new char[256];
      while (buf[i]) {
        if (escape) {
          arg1[y++] = buf[i];
          escape = false;
        } else {
          if (buf[i] == ' ') {
            if (!quote) {
              arg1[y] = 0;
              args[x] = arg1;
              x++;
              y = 0;
              arg1 = new char[256];
            } else
              arg1[y++] = buf[i];
          } else if (buf[i] == '"') {
            if (quote) {
              quote = false;
            } else {
              quote = true;
            }
          } else if (buf[i] == '\\') {
            escape = true;
          } else
            arg1[y++] = buf[i];
        }
        i++;
      }
      arg1[y] = 0;
      args[x++] = arg1;
      args[x] = 0;

      ConcatenateString(buf2, args[0], 1024);

      if (!args[1]) {
        CreateProcess(buf2, wait);
      } else {
        for (int y = 0; y < x; y++) {
          args[y] = args[y + 1];
        }
        CreateProcess(buf2, wait, args);
      }

      if (GetError() != STATUS_OK)
        c->Write("The specified program could not be found.\n\n");
      delete[] arg1;
    }
  }

  delete[] buf;
  delete[] buf2;
}
