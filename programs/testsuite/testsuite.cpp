/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Test suite
 * Desktop Core Application
 ****************************************/

#include <ctype.h>
#include <desktop.h>
#include <list>
#include <stdio.h>
#include <stdlib.h>
using namespace Desktop;
using namespace std;

int main(int argc, char *argv[]) {
  printf("Kernel-mode test suite:\n");
  CreateDriver("/Boot Disk/Desktop/Drivers/Test");

  printf("User-mode test suite:\n");

  printf("std::list... \n");
  // std::list
  list<int> a;
  list<int> b;

  a.push_back(5);
  a.push_back(10);

  b.push_back(3);

  // b = a;

  printf("Test-suite complete!");
}
