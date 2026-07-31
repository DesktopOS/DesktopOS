/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Display version information
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
#include <stdio.h>
using namespace Desktop;

int main() {
  Version ver;
  GetVersion(&ver);

  puts("\nDesktop Operating System");
  printf("Version %u.%u.%u", ver.major, ver.minor, ver.subminor);

  if (ver.betaStatus < VERSION_BETA_1)
    puts(" Alpha");
  else if (ver.betaStatus < VERSION_FINAL)
    puts(" Beta");
  puts("Copyright (C)2003-2011 Andrew Harper\n\n");
}
