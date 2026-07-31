/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Console driver
 * Desktop Core Driver
 ****************************************/

#include <io.h>
#include <kernel.h>
#include <process.h>
using namespace Kernel;

Status ReadBits();
Status WriteBits(unsigned bits);

DriverExport Status InitializeDriver(Driver *drv) {
  Device *port = new Device("/System/Devices/Parallel Port", drv);
  if (!port)
    return GetError();
  IoReadPort(0x379);
  IoWritePort(0x37a, 0);
  IoReadPort(0x379);
  return STATUS_OK;
}

Status ReadBits() { return (Status)IoReadPort(0x378); }

Status WriteBits(unsigned bits) {
  IoWritePort(0x378, bits);
  return STATUS_OK;
}

DriverExport int Control(IoRequest *ioreq, int code, int param1, int param2, int param3, int param4,
                         int param5) {
  IoControlNextDevice(ioreq, code, param1, param2, param3, param4, param5);
  switch (code) {
  case PARALLEL_READ_BITS:
    return ReadBits();
  case PARALLEL_WRITE_BITS:
    return WriteBits(param1);
  default:
    return STATUS_NOT_IMPLEMENTED;
  }
}
