/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Load driver
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
#include <stdio.h>
using namespace Desktop;

int main(int argc, char *argv[]) {
  if (argc < 2) {
    puts("Usage: startdriver filename");
    puts("Loads a driver, specified by 'filename'. You can specify multiple drivers to load.\n");
  } else {
    for (int i = 1; i < argc; i++) {
      char buf[256];
      Driver driver = CreateDriver(argv[i]);
      driver.GetName(buf);
      printf("%s loaded\n", buf);
    }
    puts("");
  }
}
