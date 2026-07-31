/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Mount filesystem
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
using namespace Desktop;

int main(int argc, char *argv[]) {
  Object *c = Open("/System/Devices/Console");
  if (argc <= 1) {
    Device *drive = (Device *)Open("/System/Devices/CD-ROM");
    if (drive) {
      if (drive->Control(ATAPI_EJECT) != STATUS_OK)
        c->Write("Could not eject drive\n\n");
    } else
      c->Write("No CD-ROM drive found\n\n");
  } else {
    for (int i = 1; i < argc; i++) {
      Device *drive = (Device *)Open(argv[i]);
      if (drive) {
        if (drive->Control(ATAPI_EJECT) != STATUS_OK)
          c->Write("Could not eject drive\n\n");
      } else
        c->Write("Drive not found\n\n");
    }
  }
}
