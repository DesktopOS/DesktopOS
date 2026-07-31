/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Fixed disk partition manager
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
using namespace Desktop;

void Display(int num);
Device *c;
char *mbr;

int main(int argc, char *argv[]) {
  c = (Device *)Open("/System/Devices/Console");
  if (argc < 2) {
    c->Write("Usage: fdisk drive\n");
    c->Write("Allows you to view the partitions on 'drive'.\n\n");
  } else {
    Object *drive = Open(argv[1]);
    if (!drive) {
      c->Write("Could not find drive\n\n");
      return 0;
    }

    mbr = new char[512];
    if (drive->Read(mbr, 512) != STATUS_OK) {
      c->Write("Unknown error\n\n");
      return 0;
    }

    c->Control(CONSOLE_CLEAR_SCREEN);
    c->Write("\n\n                          Disk Partition Manager\n\n\n");
    c->Write(" Number    Type                       Starting sector     Size in MB     Active\n");
    c->Write(" ------------------------------------------------------------------------------\n");
    for (int i = 0; i < 4; i++)
      Display(i);
    c->Write("\n\n\n");
  }
}

void Display(int num) {
  char buf[32];
  char padding[64];
  ToString(num + 1, buf);
  c->Write("\n ");
  c->Write(buf);
  c->Write(":        ");

  char *part = (char *)(mbr + 0x1be + num * 0x10);
  unsigned char type = (unsigned char)*(part + 4);
  switch (type) {
  case 0:
    c->Write("NOT PRESENT");
    return;
    break;
  case 0x1:
    c->Write("FAT12                      ");
    break;
  case 0x4:
  case 0x6:
    c->Write("FAT16                      ");
    break;
  case 0x7:
    c->Write("NTFS                       ");
    break;
  case 0xb:
  case 0xc:
    c->Write("FAT32                      ");
    break;
  case 0x82:
    c->Write("Linux Swap                 ");
    break;
  case 0x83:
    c->Write("Linux                      ");
    break;
  case 0xa5:
    c->Write("FreeBSD                    ");
    break;
  case 0xa8:
  case 0xab:
    c->Write("Mac OS X                   ");
    break;
  case 0xbe:
  case 0xbf:
    c->Write("Solaris                    ");
    break;
  case 0xeb:
    c->Write("BeFS                       ");
    break;
  case 0xee:
  case 0xef:
    c->Write("EFI                        ");
    break;
  default:
    c->Write("UNKNOWN ");
    ToString(type, buf, 16);
    PadString(buf, padding, 19);
    c->Write(padding);
    break;
  }

  unsigned s4 = (unsigned)*(part + 0xB);
  unsigned s3 = (unsigned)*(part + 0xA);
  unsigned s2 = (unsigned)*(part + 0x9);
  unsigned s1 = (unsigned)*(part + 0x8);
  unsigned start = (s4 << 24) + (s3 << 16) + (s2 << 8) + s1;
  ToString(start, buf, 10);
  PadString(buf, padding, 20);
  c->Write(padding);

  s4 = (unsigned)*(part + 0xF);
  s3 = (unsigned)*(part + 0xE);
  s2 = (unsigned)*(part + 0xD);
  s1 = (unsigned)*(part + 0xC);
  unsigned size = (s4 << 24) + (s3 << 16) + (s2 << 8) + s1;
  ToString(size / 0x800, buf, 10);
  PadString(buf, padding, 20);
  c->Write(padding);

  if ((unsigned char)*part == 0x80)
    c->Write("A");
}
