/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Device object
 * Desktop Core Library
 ****************************************/

#include <desktop.h>
using namespace Desktop;

extern unsigned long param[8];
extern unsigned long retval;

Device::Device(unsigned handle) : Object(handle) {}

Device::Device(const Device &rhs) : Object(rhs) {}

Status Device::Attach(Device *filter, AttachPosition position) {
  param[0] = handle;
  param[1] = (filter ? filter->handle : 0);
  param[2] = position;
  SYSCALL(DEVICE_ATTACH);
  return (Status)retval;
}

int Device::Control(int code, unsigned param1, unsigned param2, unsigned param3, unsigned param4,
                    unsigned param5) {
  int ret;
  param[0] = handle;
  param[1] = code;
  param[2] = param1;
  param[3] = param2;
  param[4] = param3;
  param[5] = param4;
  param[6] = param5;
  param[7] = reinterpret_cast<unsigned>(&ret);
  SYSCALL(DEVICE_CONTROL);
  return ret;
}
