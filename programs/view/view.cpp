/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * View file contents
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
#include <stdio.h>
using namespace Desktop;

int main(int argc, char *argv[]) {
  if (argc < 2) {
    puts("Usage: view filename");
    puts("Displays the contents of one or more files, specified by 'filename'.\n");
  } else {
    for (int i = 1; i < argc; i++) {
      Object *file = Open(argv[i], FILE_READ, FILE_OPEN_ONLY);
      if (!file) {
        Status error = GetError();
        if (error == STATUS_NOT_FOUND) {
          puts("File not found\n");
        } else {
          printf("Unknown error: code %d\n\n", error);
        }
      } else {
        char *buffer = 0;
        int size = 0;
        if (file->GetSize() == -1) {
          size = 512;
          buffer = new char[513];
          buffer[512] = 0;
        } else if (file->GetSize() == 0) {
          GetCurrentProcess()->Terminate();
        } else {
          size = file->GetSize();
          buffer = new char[file->GetSize() + 1];
          buffer[file->GetSize()] = 0;
        }
        if (FAILURE(file->Read(buffer, size)))
          puts("Only files may be viewed\n");
        else {
          puts(buffer);
        }
        file->Close();
      }
    }
  }
}
