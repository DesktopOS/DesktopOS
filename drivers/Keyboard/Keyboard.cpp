/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Keyboard driver
 * Desktop Core Component
 ****************************************/

#include <io.h>
#include <kernel.h>
#include <object.h>
#include <process.h>
using namespace Kernel;

#define RAW3_LEFT_CTRL 0x11
#define RAW3_LEFT_SHIFT 0x12
#define RAW3_CAPS_LOCK 0x14
#define RAW3_LEFT_ALT 0x19
#define RAW3_RIGHT_ALT 0x39
#define RAW3_RIGHT_CTRL 0x58
#define RAW3_RIGHT_SHIFT 0x59
#define RAW3_SCROLL_LOCK 0x5F
#define RAW3_NUM_LOCK 0x76
#define RAW3_DEL 0x64
#define KEY_F1 0x80
#define KEY_F2 (KEY_F1 + 1)
#define KEY_F3 (KEY_F2 + 1)
#define KEY_F4 (KEY_F3 + 1)
#define KEY_F5 (KEY_F4 + 1)
#define KEY_F6 (KEY_F5 + 1)
#define KEY_F7 (KEY_F6 + 1)
#define KEY_F8 (KEY_F7 + 1)
#define KEY_F9 (KEY_F8 + 1)
#define KEY_F10 (KEY_F9 + 1)
#define KEY_F11 (KEY_F10 + 1)
#define KEY_F12 (KEY_F11 + 1)
/* cursor keys */
#define KEY_INS 0x90
#define KEY_DEL (KEY_INS + 1)
#define KEY_HOME (KEY_DEL + 1)
#define KEY_END (KEY_HOME + 1)
#define KEY_PGUP (KEY_END + 1)
#define KEY_PGDN (KEY_PGUP + 1)
#define KEY_LFT (KEY_PGDN + 1)
#define KEY_UP (KEY_LFT + 1)
#define KEY_DN (KEY_UP + 1)
#define KEY_RT (KEY_DN + 1)
/* print screen/sys rq and pause/break */
#define KEY_PRNT (KEY_RT + 1)
#define KEY_PAUSE (KEY_PRNT + 1)
/* these return a value but they could also act as additional meta keys */
#define KEY_LWIN (KEY_PAUSE + 1)
#define KEY_RWIN (KEY_LWIN + 1)
#define KEY_MENU (KEY_RWIN + 1)

/* "meta bits"
0x0100 is reserved for non-ASCII keys, so start with 0x200 */
#define KBD_META_ALT 0x0200   /* Alt is pressed */
#define KBD_META_CTRL 0x0400  /* Ctrl is pressed */
#define KBD_META_SHIFT 0x0800 /* Shift is pressed */
#define KBD_META_ANY (KBD_META_ALT | KBD_META_CTRL | KBD_META_SHIFT)
#define KBD_META_CAPS 0x1000 /* CapsLock is on */
#define KBD_META_NUM 0x2000  /* NumLock is on */
#define KBD_META_SCRL 0x4000 /* ScrollLock is on */

struct KeyboardInfo {
  Queue *queue;
  bool caps;
  bool escaped;
  bool num;
  bool scrl;
  bool shift;
  bool wait, echo;
};

Device *console;
Device *dev;
Driver *drv;
volatile KeyboardInfo *info;

Status GetCharacter();
void KeyboardInterruptHandler();
void WritePort(unsigned adr, unsigned data);
int ReadPort();
int WritePortAndWait(unsigned val);
int ScancodeToChar(unsigned code);
Status GetLights(bool *num, bool *caps, bool *scrl);
Status SetLights(bool num, bool caps, bool scrl);
Status WaitForEnter(bool wait);
Status EchoInput(bool echo);

DriverExport Status InitializeDriver(Driver *driver) {
  console = (Device *)Open("/System/Devices/Console");
  drv = driver;
  dev = new Device("/System/Devices/Keyboard", drv);
  if (!dev)
    return GetError();
  dev->extra = new KeyboardInfo;
  info = (KeyboardInfo *)(dev->extra);

  info->queue = new Queue();
  info->escaped = false;
  info->caps = false;
  info->num = false;
  info->scrl = false;
  info->shift = false;
  info->wait = true;
  info->echo = (console ? true : false);

  while (ReadPort() != -1)
    ;
  if (WritePortAndWait(0xF5) != 0)
    return DEVICE_ERROR;
  WritePort(0x64, 0x60);
  WritePort(0x60, 0x65);
  if (WritePortAndWait(0xF0) != 0)
    return DEVICE_ERROR;
  if (WritePortAndWait(2) != 0)
    return DEVICE_ERROR;
  if (WritePortAndWait(0xF4) != 0)
    return DEVICE_ERROR;

  IoRegisterInterrupt(33, &KeyboardInterruptHandler);
  SetLights(info->num, info->caps, info->scrl);
  return STATUS_OK;
}

void KeyboardInterruptHandler() {
  unsigned scancode = IoReadPort(0x60);
  scancode = ScancodeToChar(scancode);
  if (scancode) {
    info->queue->Enqueue(new GenericItem(scancode));
    ObRemoveThreadWaitForObject(dev);
  }
}

Status GetCharacter() {
  if (info->queue->IsEmpty())
    AddThreadWaitForObject(dev);

  char key;
  GenericItem *keyItem;
  keyItem = (GenericItem *)info->queue->Dequeue();
  key = keyItem->value;
  delete keyItem;
  return (Status)key;
}

DriverExport fileoffset Read(IoRequest *ioreq, char *buffer, fileoffset length, fileoffset start) {
  IoReadNextDevice(ioreq, buffer, length, start);
  char key;
  GenericItem *keyItem;
  int i = 0;

  while (true) {
    if (info->queue->IsEmpty())
      AddThreadWaitForObject(dev);
    keyItem = (GenericItem *)info->queue->Dequeue();
    if (!keyItem)
      continue;
    key = keyItem->value;
    delete keyItem;
    if (!info->wait) {
      buffer[0] = key;
      return 1;
    }
    if (key > 31 && key < 127) {
      buffer[i++] = key;
      if (info->echo)
        console->Control(CONSOLE_WRITE_CHARACTER, key);
    }
    if (key == '\n') {
      buffer[i] = 0;
      if (info->echo)
        console->Write("\n");
      return i + 1;
    }
    if (key == 8) {
      if (i > 0) {
        i--;
        if (info->echo)
          console->Control(CONSOLE_WRITE_CHARACTER, 8);
      }
    }
  }
}

void WritePort(unsigned adr, unsigned data) {
  unsigned long timeout;
  unsigned stat;

  for (timeout = 500000L; timeout != 0; timeout--) {
    stat = IoReadPort(0x64);
    if ((stat & 0x02) == 0)
      break;
  }
  if (timeout == 0)
    return;
  IoWritePort(adr, data);
}

int ReadPort() {
  unsigned long timeout;
  unsigned stat, data;

  for (timeout = 500000L; timeout != 0; timeout--) {
    stat = IoReadPort(0x64);
    if (stat & 0x01) {
      data = IoReadPort(0x60);
      if ((stat & 0xC0) == 0)
        return data;
    }
  }
  return -1;
}

int WritePortAndWait(unsigned val) {
  int got;

  WritePort(0x60, val);
  got = ReadPort();
  if (got != 0xFA)
    return -1;
  return 0;
}

int ScancodeToChar(unsigned code) {
  static const unsigned char map[] = {/* 00 */ 0, 0x1B, '1', '2', '3', '4', '5', '6',
                                      /* 08 */ '7', '8', '9', '0', '-', '=', '\b', '\t',
                                      /* 10 */ 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i',
                                      /* 1Dh is left Ctrl */
                                      /* 18 */ 'o', 'p', '[', ']', '\n', 0, 'a', 's',
                                      /* 20 */ 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';',
                                      /* 2Ah is left Shift */
                                      /* 28 */ '\'', '`', 0, '\\', 'z', 'x', 'c', 'v',
                                      /* 36h is right Shift */
                                      /* 30 */ 'b', 'n', 'm', ',', '.', '/', 0, 0,
                                      /* 38h is left Alt, 3Ah is Caps Lock */
                                      /* 38 */ 0, ' ', 0, KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5,
                                      /* 45h is Num Lock, 46h is Scroll Lock */
                                      /* 40 */ KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10, 0, 0, KEY_HOME,
                                      /* 48 */ KEY_UP, KEY_PGUP, '-', KEY_LFT, '5', KEY_RT, '+', KEY_END,
                                      /* 50 */ KEY_DN, KEY_PGDN, KEY_INS, KEY_DEL, 0, 0, 0, KEY_F11,
                                      /* 58 */ KEY_F12};
  static const unsigned char shift_map[] = {/* 00 */ 0, 0x1B, '!', '@', '#', '$', '%', '^',
                                            /* 08 */ '&', '*', '(', ')', '_', '+', '\b', '\t',
                                            /* 10 */ 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I',
                                            /* 1Dh is left Ctrl */
                                            /* 18 */ 'O', 'P', '{', '}', '\n', 0, 'A', 'S',
                                            /* 20 */ 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':',
                                            /* 2Ah is left Shift */
                                            /* 28 */ '"', '~', 0, '|', 'Z', 'X', 'C', 'V',
                                            /* 36h is right Shift */
                                            /* 30 */ 'B', 'N', 'M', '<', '>', '?', 0, 0,
                                            /* 38h is left Alt, 3Ah is Caps Lock */
                                            /* 38 */ 0, ' ', 0, KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5,
                                            /* 45h is Num Lock, 46h is Scroll Lock */
                                            /* 40 */ KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10, 0, 0, KEY_HOME,
                                            /* 48 */ KEY_UP, KEY_PGUP, '-', KEY_LFT, '5', KEY_RT, '+', KEY_END,
                                            /* 50 */ KEY_DN, KEY_PGDN, KEY_INS, KEY_DEL, 0, 0, 0, KEY_F11,
                                            /* 58 */ KEY_F12};

  if (info->escaped) {
    info->escaped = false;
    switch (code) {
    case 0x1c:
      return '\n';
    }
    return 0;
  } else if (code == 0xe0) {
    info->escaped = true;
    return 0;
  } else {
    switch (code) {
    case 0x2a:
    case 0x36:
      info->shift = true;
      return 0;
    case 0xaa:
    case 0xb6:
      info->shift = false;
      return 0;
    case 0x3a:
      info->caps = !info->caps;
      SetLights(info->num, info->caps, info->scrl);
      return 0;
    case 0x45:
      info->num = !info->num;
      SetLights(info->num, info->caps, info->scrl);
      return 0;
    case 0x46:
      info->scrl = !info->scrl;
      SetLights(info->num, info->caps, info->scrl);
      return 0;
    }
    if (code & 0x80)
      return 0;
    if (info->shift && !info->caps)
      return shift_map[code];
    if (!info->shift && !info->caps)
      return map[code];

    char temp = map[code];
    if (!info->shift && info->caps) {
      if (temp >= 'a' && temp <= 'z')
        return shift_map[code];
      else
        return map[code];
    }
    if (info->shift && info->caps) {
      if (temp >= 'a' && temp <= 'z')
        return temp;
      else
        return shift_map[code];
    }
  }
  return 0;
}

Status GetLights(bool *num, bool *caps, bool *scrl) {
  *num = info->num;
  *caps = info->caps;
  *scrl = info->scrl;
  return STATUS_OK;
}

Status SetLights(bool num, bool caps, bool scrl) {
  WritePort(0x60, 0xED);
  WritePort(0x60, scrl | (num * 2) | (caps * 4));
  return STATUS_OK;
}

Status WaitForEnter(bool wait) {
  info->wait = wait;
  return STATUS_OK;
}

Status EchoInput(bool echo) {
  if (!console)
    return STATUS_NOT_FOUND;
  info->echo = echo;
  return STATUS_OK;
}

DriverExport int Control(IoRequest *ioreq, int code, int param1, int param2, int param3, int param4, int param5) {
  IoControlNextDevice(ioreq, code, param1, param2, param3, param4, param5);
  switch (code) {
  case KEYBOARD_GET_CHARACTER:
    return GetCharacter();
  case KEYBOARD_SET_LIGHTS:
    return SetLights(param1, param2, param3);
  case KEYBOARD_GET_LIGHTS:
    return GetLights((bool *)param1, (bool *)param2, (bool *)param3);
  case KEYBOARD_ECHO_INPUT:
    return EchoInput(param1);
  case KEYBOARD_WAIT_FOR_ENTER:
    return WaitForEnter(param1);
  default:
    return STATUS_NOT_IMPLEMENTED;
  }
}
