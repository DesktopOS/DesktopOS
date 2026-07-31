/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Delete object
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
#include <string.h>
using namespace Desktop;

int main(int argc, char *argv[]) {
  Object *c = Open("/System/Devices/Console");
  char buf[256];

  if (argc < 2) {
    c->Write("Usage: del filename\n");
    c->Write("Deletes the file 'filename'. You can specify more than one file.\n\n");
  } else {
    for (int i = 1; i < argc; i++) {
      Object *keyb = Open("/System/Devices/Keyboard");
      c->Write("Are you sure you want to delete '");
      c->Write(argv[i]);
      c->Write("'? ");
      keyb->Read(buf, 1);
      if (!strcmp(buf, "Y") || !strcmp(buf, "y")) {
        Status err = Delete(argv[i]);
        if (err == DIRECTORY_NOT_EMPTY)
          c->Write("Directory not empty\n\n");
        else if (err == STATUS_NOT_FOUND)
          c->Write("File not found\n\n");
        else if (err != STATUS_OK)
          c->Write("Access denied\n\n");
      }
    }
  }
}
