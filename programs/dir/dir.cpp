/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * List directory contents
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
#include <stdio.h>
using namespace Desktop;

void ListDirectory();

int main(int argc, char *argv[]) {
  if (argc > 1) {
    for (int i = 1; i < argc; i++) {
      Status ret = ChangeDirectory(argv[i]);
      if (ret == STATUS_NOT_FOUND)
        puts("Directory not found\n\n");
      else if (ret == NOT_A_DIRECTORY)
        puts("Not a directory\n\n");
      else
        ListDirectory();
    }
  } else
    ListDirectory();
  putchar('\n');
}

void ListDirectory() {
  char buf[256];
  GetCurrentDirectory(buf);

  Object *dir = Open(buf);
  printf("\nListing of files in '%s'\n\n", buf);
  ObjectInfo info;
  unsigned displaySize = 0;
  char displayType[8];
  char deviceType[32];

  while (dir->GetNextChild(&info)) {
    if (info.size >= 0x100000) {
      displaySize = info.size / 0x100000;
      CopyString(displayType, "MB", 8);
    } else if (info.size >= 0x400) {
      displaySize = info.size / 0x400;
      CopyString(displayType, "KB", 8);
    } else if (info.size >= 0) {
      displaySize = info.size;
      CopyString(displayType, "bytes", 8);
    }

    if (info.type == DEVICE)
      CopyString(deviceType, "Device", 32);
    else if (info.type == PROCESS)
      CopyString(deviceType, "Process", 32);
    else if (info.type == THREAD)
      CopyString(deviceType, "Thread", 32);
    else if (info.type == TIMER)
      CopyString(deviceType, "Timer", 32);
    else if (info.type == EVENT)
      CopyString(deviceType, "Event", 32);
    else if (info.type == DRIVER)
      CopyString(deviceType, "Driver", 32);
    else if (info.isDirectory)
      CopyString(deviceType, "Directory", 32);
    else
      CopyString(deviceType, "File", 32);

    if (info.size >= 0)
      printf("%-38s     %-12s     %6u %s\n", info.name, deviceType, displaySize, displayType);
    else
      printf("%-38s     %-12s\n", info.name, deviceType);
  }
}
