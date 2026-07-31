/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Display uptime
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
using namespace Desktop;

int main() {
  unsigned uptime = GetUptime();
  unsigned days, hours, minutes, seconds;
  char buffer[64];
  uptime /= 1000;
  days = uptime / 86400;
  uptime -= days * 86400;
  hours = uptime / 3600;
  uptime -= hours * 3600;
  minutes = uptime / 60;
  uptime -= minutes * 60;
  seconds = uptime;
  Object *c = Open("/System/Devices/Console");
  c->Write("Desktop has been running for ");
  if (days) {
    ToString(days, buffer);
    c->Write(buffer);
    if (days == 1)
      c->Write(" day, ");
    else
      c->Write(" days, ");
  }
  if (hours) {
    ToString(hours, buffer);
    c->Write(buffer);
    if (hours == 1)
      c->Write(" hour, ");
    else
      c->Write(" hours, ");
  }
  if (minutes) {
    ToString(minutes, buffer);
    c->Write(buffer);
    if (minutes == 1)
      c->Write(" minute, ");
    else
      c->Write(" minutes, ");
  }
  ToString(seconds, buffer);
  c->Write(buffer);
  if (seconds == 1)
    c->Write(" second\n\n");
  else
    c->Write(" seconds\n\n");
}
