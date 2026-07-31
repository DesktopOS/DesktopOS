/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Floppy disk driver
 * Desktop Core Driver
 ****************************************/

#include <debug.h>
#include <io.h>
#include <kernel.h>
#include <memory.h>
#include <process.h>
using namespace Kernel;

void Reset();
bool Wait(bool);
int Get();
void Send(int);
bool Seek(int);
void MotorOn();
void MotorOff();
void Recalibrate();
void FloppyTimer();
void FloppyDone();
bool ReadWrite(int block, char *buffer, bool read);
void DMAtransfer(int channel, long physaddr, int length, bool read);
void BlockToHTS(int block, int *head, int *track, int *sector);

typedef struct {
  unsigned char page;
  unsigned char offset;
  unsigned char length;
} DmaChannel;

typedef struct {
  void *dma;
  volatile bool ioDone;
  bool motor, dchange;
  int mtick, tmout;
  unsigned char status[7];
  unsigned char statsz, sr0, fdc_track;
  Semaphore *lock;
} FloppyInfo;

Driver *driver;
volatile FloppyInfo *info;

DriverExport Status InitializeDriver(Driver *drv) {
  driver = drv;
  Device *flp = new Device("/System/Devices/Floppy", driver);
  if (!flp)
    return GetError();
  flp->extra = new FloppyInfo;
  info = (FloppyInfo *)(flp->extra);

  IoRegisterInterrupt(38, &FloppyDone);
  info->dma = AllocateLowMemory(512);
  info->motor = false;
  info->lock = CreateSemaphore();
  DbgPrintf("Creating floppy timer thread");
  CreateThread(&FloppyTimer, 0, GetSystemProcess());
  DbgPrintf("Calling floppy reset");
  Reset();
  Send(0x10);
  Get();
  return STATUS_OK;
}

void FloppyDone() { info->ioDone = true; }

void FloppyTimer() {
  while (true) {
    Sleep(55);
    info->lock->Wait();
    if (info->tmout)
      --(info->tmout);
    if (info->mtick > 0)
      --(info->mtick);
    else if (!info->mtick && info->motor) {
      IoWritePort(0x3f2, 0x0c);
      info->motor = false;
    }
    info->lock->Release();
  }
}

void Reset() {
  info->mtick = 0;
  info->tmout = 0;
  info->motor = false;

  IoWritePort(0x3f2, 0);
  IoWritePort(0x3f4, 0);
  IoWritePort(0x3f2, 0x0c);
  info->ioDone = true;
  Wait(true);

  Send(0x03);
  Send(0xdf);
  Send(0x02);
  Seek(1);
  Recalibrate();
  info->dchange = false;
}

bool Wait(bool sense) {
  info->tmout = 18;
  while (!info->ioDone && info->tmout)
    ;

  info->statsz = 0;
  while ((info->statsz < 7) && (IoReadPort(0x3f4) & (1 << 4)))
    info->status[info->statsz++] = Get();

  if (sense) {
    Send(0x08);
    info->sr0 = Get();
    info->fdc_track = Get();
  }
  info->ioDone = false;

  if (!info->tmout) {
    if (IoReadPort(0x3f7) & 0x80)
      info->dchange = true;
    return false;
  } else
    return true;
}

void Send(int byte) {
  volatile int msr;
  int tmo;

  for (tmo = 0; tmo < 128; tmo++) {
    msr = IoReadPort(0x3f4);
    if ((msr & 0xc0) == 0x80) {
      IoWritePort(0x3f5, byte);
      return;
    }
    IoReadPort(0x80);
  }
}

int Get() {
  volatile int msr;
  int tmo;

  for (tmo = 0; tmo < 128; tmo++) {
    msr = IoReadPort(0x3f4);
    if ((msr & 0xd0) == 0xd0)
      return IoReadPort(0x3f5);
    IoReadPort(0x80);
  }
  return -1;
}

bool Seek(int track) {
  if (info->fdc_track == track)
    return true;
  MotorOn();

  Send(0x0f);
  Send(0);
  Send(track);
  if (!Wait(true))
    return false;
  Sleep(15);
  MotorOff();

  if ((info->sr0 != 0x20) || (info->fdc_track != track))
    return false;
  else
    return true;
}

void MotorOn() {
  if (!info->motor) {
    info->mtick = -1;
    IoWritePort(0x3f2, 0x1c);
    Sleep(500);
    info->motor = true;
  }
}

void MotorOff() {
  if (info->motor)
    info->mtick = 36;
}

void Recalibrate() {
  MotorOn();
  Send(0x07);
  Send(0);
  Wait(true);
  MotorOff();
}

DriverExport fileoffset Read(IoRequest *ioreq, char *buffer, fileoffset length, fileoffset start) {
  if (length % 512)
    return STATUS_INVALID_PARAMETER;
  IoReadNextDevice(ioreq, buffer, length, start);

  int i = start / 512;
  int bufoffset = 0;
  for (int x = 0; x < length / 512; x++) {
    if (!ReadWrite(i++, buffer + bufoffset, true)) {
      return STATUS_READ_ERROR;
    }
    bufoffset += 512;
  }
  return length;
}

DriverExport fileoffset Write(IoRequest *ioreq, const char *buffer, fileoffset length,
                              fileoffset start) {
  if (length % 512)
    return STATUS_INVALID_PARAMETER;
  IoWriteNextDevice(ioreq, buffer, length, start);

  int i = start / 512;
  int bufoffset = 0;
  for (int x = 0; x < length / 512; x++) {
    if (!ReadWrite(i++, const_cast<char *>(buffer) + bufoffset, false)) {
      return STATUS_WRITE_ERROR;
    }
    bufoffset += 512;
  }
  return length;
}

bool ReadWrite(int block, char *buffer, bool read) {
  int head, track, sector, tries;

  BlockToHTS(block, &head, &track, &sector);

  info->lock->Wait();
  MotorOn();
  if (!read && buffer)
    memcpy(info->dma, buffer, 512);

  for (tries = 0; tries < 3; tries++) {
    if (IoReadPort(0x3f7) & 0x80) {
      info->dchange = true;
      Seek(1);
      Recalibrate();
      MotorOff();
      info->lock->Release();
      return false;
    }

    if (!Seek(track)) {
      MotorOff();
      info->lock->Release();
      return false;
    }

    IoWritePort(0x3f7, 0);

    if (read) {
      DMAtransfer(2, (long)info->dma & 0xFFFFFF, 512, false);
      Send(0xe6);
    } else {
      DMAtransfer(2, (long)info->dma & 0xFFFFFF, 512, true);
      Send(0xc5);
    }

    Send(head << 2);
    Send(track);
    Send(head);
    Send(sector);
    Send(2);
    Send(18);
    Send(0x1b);
    Send(0xff);

    if (!Wait(false)) {
      info->lock->Release();
      return false;
    }

    if ((info->status[0] & 0xc0) == 0)
      break;

    Recalibrate();
  }

  MotorOff();

  if (read && buffer)
    memcpy(buffer, info->dma, 512);

  info->lock->Release();
  return (tries != 3);
}

void BlockToHTS(int block, int *head, int *track, int *sector) {
  *head = (block % (18 * 2)) / (18);
  *track = block / (18 * 2);
  *sector = block % 18 + 1;
}

void DMAtransfer(int channel, long physaddr, int length, bool read) {
  long page, offset;
  const static DmaChannel dmainfo[] = {
      {0x87, 0x00, 0x01}, {0x83, 0x02, 0x03}, {0x81, 0x04, 0x05}, {0x82, 0x06, 0x07}};

  page = physaddr >> 16;
  offset = physaddr & 0xffff;
  length -= 1;

  DisabledInterruptsRegion dir;
  IoWritePort(0x0a, channel | 4);
  IoWritePort(0x0c, 0);
  IoWritePort(0x0b, (read ? 0x48 : 0x44) + channel);
  IoWritePort(dmainfo[channel].page, page);
  IoWritePort(dmainfo[channel].offset, offset & 0xff);
  IoWritePort(dmainfo[channel].offset, offset >> 8);
  IoWritePort(dmainfo[channel].length, length & 0xff);
  IoWritePort(dmainfo[channel].length, length >> 8);
  IoWritePort(0x0a, channel);
}
