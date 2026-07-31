/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * FAT file system
 * Desktop Core Component
 ****************************************/

#include <const.h>
#include <io.h>
#include <kernel.h>
#include <object.h>
#include <process.h>
#include <runtime.h>
using namespace Kernel;

typedef struct {
  Object *drive;
  unsigned short blockSize;
  unsigned rootLength;
  unsigned rootSector;
  unsigned size;
} CdfsInfo;

void StripIsoVersion(char *name);

DriverExport Status Mount(Driver *driver, Object *image, const char *directory) {
  Device *dev = new Device(directory, driver);
  if (!dev)
    return GetError();
  dev->query = dev;
  dev->canHaveChildren = true;
  CdfsInfo *info = new CdfsInfo;
  dev->extra = info;
  info->drive = image;

  char *pvd = new char[2048];
  unsigned long *lpvd = (unsigned long *)pvd;
  RETURN_FAILURE_STATUS((Status)image->Read(pvd, 2048, 0x8000));
  if (pvd[1] != 'C' || pvd[2] != 'D' || pvd[3] != '0' || pvd[4] != '0' || pvd[5] != '1')
    return INVALID_FILESYSTEM;

  info->blockSize = (unsigned short)lpvd[32];
  info->size = lpvd[20] * info->blockSize;
  dev->size = info->size;

  info->rootSector = *(unsigned long *)(pvd + 0x9e);
  info->rootLength = *(unsigned long *)(pvd + 0xa6);
  dev->SetAttribute("$CLUSTER", (void *)info->rootSector, INTEGER);
  dev->SetAttribute("$LENGTH", (void *)info->rootLength, INTEGER);
  return STATUS_OK;
}

DriverExport fileoffset Query(IoRequest *ioreq, void *path, QueryType type, void *buffer, fileoffset length,
                              fileoffset start) {
  Device *device = ioreq->device;
  CdfsInfo *info = (CdfsInfo *)(ioreq->device->extra);

  if (type == QUERY_READ) {
    if (!buffer) {
      return STATUS_INVALID_PARAMETER;
    }

    if (((Object *)path)->canHaveChildren) {
      return STATUS_NOT_IMPLEMENTED;
    }

    int sector;
    ((Object *)path)->GetAttribute("$CLUSTER", &sector, 0);
    unsigned size = ((Object *)path)->GetSize();
    char *tempbuf = new char[((Object *)path)->GetSize() + info->blockSize];

    for (unsigned i = 0; i < size; i += info->blockSize) {
      RETURN_FAILURE(info->drive->Read(tempbuf + i, info->blockSize, i + sector * info->blockSize))
    }

    int n = 0;
    char *buf = (char *)buffer;
    for (fileoffset i = start; i < (start + length); i++)
      buf[n++] = tempbuf[i];
    delete[] tempbuf;
    return length;
  } else if (type == QUERY_GET_NEXT_CHILD) {
    if (!buffer) {
      return STATUS_INVALID_PARAMETER;
    }

    char *buf = new char[info->blockSize];
    unsigned currentSector, currentLength;
    ((Object *)path)->GetAttribute("$CLUSTER", &currentSector, 0);
    ((Object *)path)->GetAttribute("$LENGTH", &currentLength, 0);
    int idx = 0;

    for (unsigned z = 0; z < currentLength; z += info->blockSize) {
      info->drive->Read(buf, info->blockSize, currentSector * info->blockSize);
      unsigned x = 0;
      while (x < 2048) {
        if (buf[x] != 0) {
          if ((unsigned char)buf[x + 33] >= 32) {
            if (idx == length) {
              char *name = new char[buf[x + 32] + 2];
              memcpy(name, buf + x + 33, buf[x + 32]);
              name[buf[x + 32]] = 0;
              StripIsoVersion(name);
              int flags = NOT_PERSISTENT;
              if ((buf[x + 25] & 2) != 0)
                flags |= DIRECTORY;
              Object *file = new Object(0, flags);
              file->SetName(name);
              file->query = device;
              file->persistent = false;
              file->SetAttribute("$CLUSTER", (void *)*(unsigned long *)(buf + x + 2), INTEGER);
              if ((buf[x + 25] & 2) == 0) {
                file->size = *(unsigned long *)(buf + x + 10);
              } else
                file->SetAttribute("$LENGTH", (void *)*(unsigned long *)(buf + x + 10), INTEGER);
              delete[] name;
              delete[] buf;
              *(Object **)buffer = file;
              return STATUS_OK;
            }
            idx++;
          }
          x += (buf[x] & 0xFF);
        } else
          x = 2049;
      }
      currentSector++;
    }
    delete[] buf;
    return STATUS_END_OF_FILE;
  } else if (type == QUERY_OPEN) {
    if (!buffer) {
      return STATUS_INVALID_PARAMETER;
    }

    char *buf = new char[info->blockSize];
    char *temp = new char[262];
    char *pth = new char[262];
    char *name = new char[262];
    char *nameUpper = new char[262];
    char ch;
    int i = 0, t = 0;
    unsigned currentSector = info->rootSector;
    unsigned currentLength = info->rootLength;
    ToUppercase(pth, (char *)path);

  outOfLoop:
    while ((ch = pth[i++])) {
      if (ch == '/') {
        temp[t] = 0;
        for (unsigned z = 0; z < currentLength; z += info->blockSize) {
          RETURN_FAILURE(info->drive->Read(buf, info->blockSize, currentSector * info->blockSize));
          unsigned x = 0;
          while (x < 2048) {
            if (buf[x] != 0) {
              memcpy(name, buf + x + 33, buf[x + 32]);
              name[buf[x + 32]] = 0;
              StripIsoVersion(name);
              if (CompareString(name, temp)) {
                currentSector = *(unsigned long *)(buf + x + 2);
                currentLength = *(unsigned long *)(buf + x + 10);
                temp[0] = 0;
                t = 0;
                goto outOfLoop;
              }
              x += (buf[x] & 0xFF);
            } else
              x = 2049;
          }
          currentSector++;
        }
        delete[] buf;
        delete[] temp;
        delete[] pth;
        delete[] name;
        delete[] nameUpper;
        return STATUS_NOT_FOUND;
      } else
        temp[t++] = ch;
    }

    temp[t] = 0;
    for (unsigned z = 0; z < currentLength; z += info->blockSize) {
      info->drive->Read(buf, info->blockSize, currentSector * info->blockSize);
      unsigned x = 0;
      while (x < 2048) {
        if (buf[x] != 0) {
          memcpy(name, buf + x + 33, buf[x + 32]);
          name[buf[x + 32]] = 0;
          StripIsoVersion(name);
          if (CompareString(name, temp)) {
            currentSector = *(unsigned long *)(buf + x + 2);
            int flags = NOT_PERSISTENT;
            if ((buf[x + 25] & 2) != 0)
              flags |= DIRECTORY;
            Object *file = new Object(0, flags);
            file->SetName(name);
            file->SetAttribute("$CLUSTER", (void *)currentSector, INTEGER);
            file->query = device;
            file->persistent = false;
            if ((buf[x + 25] & 2) == 0) {
              file->size = *(unsigned long *)(buf + x + 10);
            } else
              file->SetAttribute("$LENGTH", (void *)*(unsigned long *)(buf + x + 10), INTEGER);
            delete[] buf;
            delete[] temp;
            delete[] pth;
            delete[] name;
            delete[] nameUpper;
            *(Object **)buffer = file;
            return STATUS_OK;
          }
          x += (buf[x] & 0xFF);
        } else
          x = 2049;
      }
      currentSector++;
    }
    delete[] buf;
    delete[] temp;
    delete[] pth;
    delete[] name;
    delete[] nameUpper;
    return STATUS_NOT_FOUND;
  }
  return STATUS_NOT_IMPLEMENTED;
}

void StripIsoVersion(char *name) {
  unsigned len = StringLength(name);
  if (name[len - 3] == '.' && name[len - 2] == ';' && name[len - 1] == '1')
    name[len - 3] = 0;
  if (name[len - 2] == ';' && name[len - 1] == '1')
    name[len - 2] = 0;
}
