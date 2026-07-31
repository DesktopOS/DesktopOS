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
  if (argc < 4) {
    c->Write("Usage: mount drive directory filesystem\n");
    c->Write("Allows you to access 'drive' via the directory 'directory'. You also must specify "
             "which filesystem the "
             "drive uses.\n\n");
  } else {
    Device *drive = (Device *)Open(argv[1]);
    Status ret = Mount(drive, argv[2], argv[3]);
    if (ret == STATUS_NOT_FOUND)
      c->Write("Could not find drive, directory, and/or filesystem\n\n");
    else if (ret == NOT_A_FILESYSTEM) {
      c->Write(argv[3]);
      c->Write(" is not a filesystem\n\n");
    } else if (ret == INVALID_FILESYSTEM) {
      c->Write(argv[1]);
      c->Write(" does not contain a ");
      c->Write(argv[3]);
      c->Write(" file system\n\n");
    } else if (ret != STATUS_OK)
      c->Write("Unknown error\n\n");
  }
}
