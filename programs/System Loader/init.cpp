/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * User initialization
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
#include <exception>
using namespace Desktop;

int main() {
  Object *c = Open("/System/Devices/Console");
  c->Write(".");
  CreateDriver("/Boot Disk/Desktop/Drivers/Null");
  c->Write(".");
  CreateDriver("/Boot Disk/Desktop/Drivers/Keyboard");
  c->Write(".\n\n");

  CreateProcess("/Boot Disk/Desktop/System/Command Shell", WAIT);
  if (GetError() != STATUS_OK)
    c->Write("Could not load shell: 'Command Shell'");
  else {
    c->Write("Desktop is shutting down...");
    Shutdown();
  }
}
