/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Attach device to another device
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
using namespace Desktop;

int main(int argc, char *argv[]) {
  Object *c = Open("/System/Devices/Console");
  if (argc < 2) {
    c->Write("Usage: move from to\n");
    c->Write("Renames 'from' to 'to'.\n\n");
  } else {
    for (int i = 1; i < argc - 1; i++) {
      Object *from = Open(argv[i]);
      if (!from)
        c->Write("File not found\n\n");
      else {
        Status ret = from->SetName(argv[argc - 1]);
        if (ret == DUPLICATE_NAME) {
          c->Write(argv[argc - 1]);
          c->Write(" already exists\n\n");
        } else if (ret != STATUS_OK)
          c->Write("Unknown error\n\n");
      }
    }
  }
}
