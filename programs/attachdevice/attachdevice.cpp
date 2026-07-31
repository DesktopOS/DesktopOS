/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Attach device to another device
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
#include <stdio.h>
#include <string.h>
using namespace Desktop;

int main(int argc, char *argv[]) {
  if (argc < 3) {
    puts("Usage: attachdevice attachTo filterDevice [position]");
    puts("Attachs a device to another device. 'filterDevice' will intercept requests heading to "
         "'attachTo'. You can "
         "attach either to the top or bottom of the device.\n");
  } else {
    char buf[256];
    Device *attachTo = (Device *)Open(argv[1]);
    Device *filter = (Device *)Open(argv[2]);
    if (!attachTo) {
      puts("Could not find device to attach\n");
      return 0;
    }
    if (!filter) {
      puts("Could not find filter device\n");
      return 0;
    }
    AttachPosition position = ATTACH_TOP;
    if (argc > 3) {
      ToUppercase(argv[3], argv[3]);
      if (!strcmp(argv[3], "BOTTOM"))
        position = ATTACH_BOTTOM;
    }
    Status ret = attachTo->Attach(filter, position);
    if (ret == INCORRECT_TYPE)
      puts("The device being attached to and/or the filter device are not devices\n");
    else if (ret != STATUS_OK)
      puts("Unknown error\n");
    else {
      filter->GetName(buf);
      printf("%s attached to ", buf);
      attachTo->GetName(buf);
      if (position == ATTACH_TOP)
        printf("top of %s\n\n", buf);
      else
        printf("bottom of %s\n\n", buf);
    }
  }
}
