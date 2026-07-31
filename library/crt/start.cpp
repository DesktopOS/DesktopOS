/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Program startup
 * Desktop Core Library
 ****************************************/

#include <desktop.h>
#include <string.h>
#include <sys/reent.h>
using namespace Desktop;

Object *Desktop::input;
Object *Desktop::output;
Object *Desktop::error;

int main(int argc, char *argv[]);
extern "C" void _init();
extern "C" void _fini();

extern "C" int _start() {
  _REENT_INIT_PTR(_REENT);
  input = new Object((unsigned)0);
  output = new Object(1);
  error = new Object(2);
  _init();
  char **args = new char *[256];
  int num = GetCurrentProcess()->GetArguments(args);
  int ret = main(num, args);
  _fini();
  exit(ret);
}
