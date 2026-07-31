/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Display current time
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
#include <stdio.h>
using namespace Desktop;

int main() {
  Time time;
  GetCurrentTime(&time);
  unsigned hour = 12;
  if (time.hour)
    hour = (time.hour > 12 ? time.hour - 12 : time.hour);

  printf("It is currently %u/%u/%u %u:%02u:%02u ", time.month, time.day, time.year, hour,
         time.minute, time.second);
  if (time.hour >= 12)
    puts("PM\n\n");
  else
    puts("AM\n\n");
}
