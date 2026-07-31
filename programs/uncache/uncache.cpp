/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Reset cache
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
using namespace Desktop;

int main() {
  Device *cache = (Device *)Open("/System/Devices/Layered/Cache");
  cache->Control(CACHE_RESET);
}
