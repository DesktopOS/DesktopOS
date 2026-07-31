/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Commandline Shell
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
using namespace Desktop;

void FastLights();
void Lights();
void SlowLights();
void WigWag();

int main(int argc, char *argv[]) {
  Thread l, nl, sl;
  if (argc == 3) {

    Device *c = (Device *)Open("/System/Devices/Console");
    c->Control(CONSOLE_CLEAR_SCREEN);
    c->Control(CONSOLE_SET_BACKGROUND_COLOR, Grey);
    c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"                    ", 30, 18);
    l = CreateThread(&WigWag);
    nl = CreateThread(&FastLights);
    sl = CreateThread(&SlowLights);
  } else if (argc == 2) {
    l = CreateThread(&Lights);
  } else {
    GetCurrentProcess()->Terminate();
  }
  Device *k = (Device *)Open("/System/Devices/Keyboard");
  k->Control(KEYBOARD_GET_CHARACTER);
  if (argc == 1) {
    l.Terminate();
    nl.Terminate();
    sl.Terminate();
  } else
    l.Terminate();
}

void FastLights() {
  Device *c = (Device *)Open("/System/Devices/Console");
  Device *k = (Device *)Open("/System/Devices/Keyboard");
  Device *port = (Device *)Open("/System/Devices/Parallel Port");
  if (!port) {
    CreateDriver("/Boot Disk/Desktop/Drivers/ParallelPort");
    port = (Device *)Open("/System/Devices/Parallel Port");
  }
  bool left = true, alt = false;
  int count = 0, total = 0;
  while (1) {
    if (count++ > 6) {
      left = !left;
      alt = false;
      c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
      c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 32, 12);
      c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 46, 12);
      c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)" ", 32, 18);
      c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)" ", 47, 18);
      port->Control(PARALLEL_WRITE_BITS, 0);
      k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
      count = 0;
      total++;
    }

    if (total == 8) {
      for (int i = 0; i < 4; i++) {
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 34, 12);
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, BrightWhite);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)" ", 47, 18);
        port->Control(PARALLEL_WRITE_BITS, 0x80);
        k->Control(KEYBOARD_SET_LIGHTS, true, false, false);
        Sleep(30);

        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 34, 12);
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)" ", 47, 18);
        port->Control(PARALLEL_WRITE_BITS, 0);
        k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
        Sleep(161);

        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 44, 12);
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, BrightWhite);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)" ", 32, 18);
        port->Control(PARALLEL_WRITE_BITS, 1);
        k->Control(KEYBOARD_SET_LIGHTS, false, false, true);
        Sleep(30);

        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 44, 12);
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)" ", 32, 18);
        port->Control(PARALLEL_WRITE_BITS, 0);
        k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
        Sleep(161);
      }
      total = 0;
    }

    if (left) {
      if (alt) {
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 34, 12);
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)" ", 47, 18);
        port->Control(PARALLEL_WRITE_BITS, 0);
        k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
        Sleep(82);
      } else {
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 34, 12);
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, BrightWhite);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)" ", 47, 18);
        port->Control(PARALLEL_WRITE_BITS, 0x80);
        k->Control(KEYBOARD_SET_LIGHTS, true, false, false);
        Sleep(33);
      }
    } else {
      if (alt) {
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 44, 12);
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)" ", 32, 18);
        port->Control(PARALLEL_WRITE_BITS, 0);
        k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
        Sleep(82);
      } else {
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 44, 12);
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, BrightWhite);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)" ", 32, 18);
        port->Control(PARALLEL_WRITE_BITS, 1);
        k->Control(KEYBOARD_SET_LIGHTS, false, false, true);
        Sleep(33);
      }
    }
    alt = !alt;
  }
}

void Lights() {
  Device *c = (Device *)Open("/System/Devices/Console");
  Device *k = (Device *)Open("/System/Devices/Keyboard");
  Device *port = (Device *)Open("/System/Devices/Parallel Port");
  if (!port) {
    CreateDriver("/Boot Disk/Desktop/Drivers/ParallelPort");
    port = (Device *)Open("/System/Devices/Parallel Port");
  }
  bool left = true, alt = false;
  int count = 0, total = 0;
  while (1) {
    if (count++ > 6) {
      left = !left;
      alt = false;
      c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
      c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 15);
      c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 15);
      port->Control(PARALLEL_WRITE_BITS, 0);
      k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
      count = 0;
      Sleep(10);
      total++;
    }

    if (total == 8) {
      for (int i = 0; i < 4; i++) {
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 15);
        port->Control(PARALLEL_WRITE_BITS, 0x80);
        k->Control(KEYBOARD_SET_LIGHTS, true, false, false);
        Sleep(30);

        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 15);
        port->Control(PARALLEL_WRITE_BITS, 0);
        k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
        Sleep(161);

        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 15);
        port->Control(PARALLEL_WRITE_BITS, 1);
        k->Control(KEYBOARD_SET_LIGHTS, false, false, true);
        Sleep(30);

        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 15);
        port->Control(PARALLEL_WRITE_BITS, 0);
        k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
        Sleep(161);
      }
      total = 0;
    }

    if (left) {
      if (alt) {
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 15);
        port->Control(PARALLEL_WRITE_BITS, 0);
        k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
        Sleep(82);
      } else {
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 15);
        port->Control(PARALLEL_WRITE_BITS, 0x80);
        k->Control(KEYBOARD_SET_LIGHTS, true, false, false);
        Sleep(33);
      }
    } else {
      if (alt) {
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 15);
        port->Control(PARALLEL_WRITE_BITS, 0);
        k->Control(KEYBOARD_SET_LIGHTS, false, false, false);
        Sleep(82);
      } else {
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 15);
        port->Control(PARALLEL_WRITE_BITS, 1);
        k->Control(KEYBOARD_SET_LIGHTS, false, false, true);
        Sleep(33);
      }
    }
    alt = !alt;
  }
}

void SlowLights() {
  Device *c = (Device *)Open("/System/Devices/Console");
  bool left = true, alt = false;
  int count = 0;
  while (1) {
    if (count++ > 6) {
      left = !left;
      alt = false;
      c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
      c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 12);
      c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 12);
      count = 0;
      Sleep(10);
    }

    if (left) {
      if (alt) {
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 12);
        Sleep(82);
      } else {
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 29, 12);
        Sleep(33);
      }
    } else {
      if (alt) {
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 12);
        Sleep(82);
      } else {
        c->Control(CONSOLE_SET_BACKGROUND_COLOR, Blue);
        c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"   ", 49, 12);
        Sleep(33);
      }
    }
    alt = !alt;
  }
}

void WigWag() {
  Device *c = (Device *)Open("/System/Devices/Console");
  bool left = true;
  while (1) {
    if (left) {
      c->Control(CONSOLE_SET_BACKGROUND_COLOR, BrightWhite);
      c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"  ", 34, 18);
      c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
      c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"  ", 44, 18);
    } else {
      c->Control(CONSOLE_SET_BACKGROUND_COLOR, Black);
      c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"  ", 34, 18);
      c->Control(CONSOLE_SET_BACKGROUND_COLOR, BrightWhite);
      c->Control(CONSOLE_WRITE_AT_POSITION, (unsigned)"  ", 44, 18);
    }
    left = !left;
    Sleep(246);
  }
}
