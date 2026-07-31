/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * ATAPI disk driver
 * Desktop Core Driver
 ****************************************/

#include <const.h>
#include <driver.h>
#include <io.h>
#include <kernel.h>
#include <process.h>
using namespace Kernel;

struct HddInfo {
  int drive;
};

DriverExport Status InitializeDriver(Driver *driver) {
  Device *ide = (Device *)Open("/System/Devices/Layered/Secondary IDE");
  if (!ide) {
    new Driver("/Boot Disk/Desktop/Drivers/Ide", DONT_OPEN);
    ide = (Device *)Open("/System/Devices/Layered/Secondary IDE");
    if (!ide)
      return GetError();
  }
  Device *drv = new Device("/System/Devices/CD-ROM", driver);
  if (!drv)
    return GetError();
  drv->Attach(ide, ATTACH_BOTTOM);
  drv->canHaveChildren = true;

  HddInfo *info = new HddInfo;
  drv->extra = info;
  info->drive = 0;
  return STATUS_OK;
}

DriverExport fileoffset Read(IoRequest *ioreq, char *buffer, fileoffset length, fileoffset start) {
  HddInfo *info = (HddInfo *)(ioreq->device->extra);
  RETURN_FAILURE(IoReadNextDevice(ioreq, buffer, length, start));

  fileoffset lengthRead;
  RETURN_FAILURE(IoControlNextDevice(ioreq, ATAPI_READ, info->drive, (int)buffer, length / 2048,
                                     start / 2048, (int)&lengthRead));

  return lengthRead;
}

DriverExport fileoffset Write(IoRequest *ioreq, const char *buffer, fileoffset length,
                              fileoffset start) {
  /*	HddInfo* info = (HddInfo*)(ioreq->device->extra);
          if (length < 1)
                  length = 1;
          IoControlNextDevice(ioreq, IDE_WRITE, info->drive, (unsigned)text, start, length);
  */
  return IoWriteNextDevice(ioreq, buffer, length, start);
}

DriverExport int Control(IoRequest *ioreq, int code, int param1, int param2, int param3, int param4,
                         int param5) {
  return IoControlNextDevice(ioreq, code, param1, param2, param3, param4, param5);
}
