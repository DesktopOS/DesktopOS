/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Null driver
 * Desktop Core Driver
 ****************************************/

#include <const.h>
#include <io.h>
#include <kernel.h>
#include <process.h>
using namespace Kernel;

Status Reset();

struct CacheInfo {
  char buffer[1457664];
  bool hasRead[2847];
};

Device *layer;
volatile CacheInfo *info;

DriverExport Status InitializeDriver(Driver *drv) {
  layer = new Device("/System/Devices/Layered/Cache", drv);
  if (!layer)
    return GetError();
  layer->extra = new CacheInfo;
  info = (CacheInfo *)(layer->extra);
  for (int i = 0; i < 2847; i++)
    info->hasRead[i] = false;
  return STATUS_OK;
}

DriverExport fileoffset Read(IoRequest *ioreq, char *buffer, fileoffset length, fileoffset start) {
  if (!buffer || start < 0 || length < 0) {
    return STATUS_INVALID_PARAMETER;
  }

  if (((start % 512) != 0) || ((length % 512) != 0) || (start / 512 + length / 512) >= 2847)
    return IoReadNextDevice(ioreq, buffer, length, start);

  int bufoffset = 0;
  for (fileoffset i = start / 512; i < start / 512 + length / 512; i++) {
    if (info->hasRead[i])
      memcpy(buffer + bufoffset, (void *)(info->buffer + start + bufoffset), 512);
    else {
      fileoffset ret = IoReadNextDevice(ioreq, buffer + bufoffset, 512, start + bufoffset);
      if (FAILURE(ret)) {
        buffer[0] = 0;
        return ret;
      }
      memcpy((void *)(info->buffer + start + bufoffset), buffer + bufoffset, 512);
      info->hasRead[i] = true;
    }
    bufoffset += 512;
  }
  return length;
}

DriverExport fileoffset Write(IoRequest *ioreq, const char *buffer, fileoffset length,
                              fileoffset start) {
  if (!buffer || start < 0 || length < -1) {
    return STATUS_INVALID_PARAMETER;
  }

  if (((start % 512) != 0) || ((length % 512) != 0) || (start / 512 + length / 512) >= 2847)
    return IoWriteNextDevice(ioreq, buffer, length, start);

  int bufoffset = 0;
  for (fileoffset i = start / 512; i < start / 512 + length / 512; i++) {
    info->hasRead[i] = true;
    memcpy((void *)(info->buffer + start + bufoffset), buffer + bufoffset, 512);
    bufoffset += 512;
  }
  return IoWriteNextDevice(ioreq, buffer, length, start);
}

Status Reset() {
  for (int i = 0; i < 2847; i++)
    info->hasRead[i] = false;
  return STATUS_OK;
}

DriverExport int Control(IoRequest *ioreq, int code, int param1, int param2, int param3, int param4,
                         int param5) {
  int ret = IoControlNextDevice(ioreq, code, param1, param2, param3, param4, param5);
  if (ret == STATUS_NOT_IMPLEMENTED) {
    switch (code) {
    case CACHE_RESET:
      return Reset();
    default:
      return STATUS_NOT_IMPLEMENTED;
    }
  }
  return ret;
}
