/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * View object information
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
using namespace Desktop;

int main(int argc, char *argv[]) {
  Object *c = Open("/System/Devices/Console");
  char buf[256];
  char *buf2 = new char[1024];
  char buf3[256];
  char *oldBuf2 = buf2;

  if (argc < 2) {
    c->Write("Usage: info filename\n");
    c->Write("Displays information about 'filename'. You can specify more than one file.\n\n");
  } else {
    for (int i = 1; i < argc; i++) {
      Object *obj = Open(argv[i]);
      if (!obj)
        c->Write("File not found\n\n");
      else {
        c->Write("\nInformation about '");
        obj->GetName(buf2);
        c->Write(buf2);
        c->Write("'\n");
        c->Write("----------------------------------------\n");

        PadString("Path: ", buf3, 20);
        c->Write(buf3);
        GetFullPath(buf2, argv[i]);
        c->Write(buf2);
        c->Write("\n");

        switch (obj->GetType()) {
        case PROCESS:
          PadString("Image name:  ", buf3, 20);
          c->Write(buf3);
          ((Process *)obj)->GetProcessName(buf);
          c->Write(buf);
          c->Write("\nPriority:           ");
          switch (((Process *)obj)->GetPriority()) {
          case 0:
          case 1:
            c->Write("Idle");
            break;
          case 2:
          case 3:
            c->Write("Very low");
            break;
          case 4:
          case 5:
            c->Write("Low");
            break;
          case 6:
          case 7:
            c->Write("Low-medium");
            break;
          case 8:
          case 9:
            c->Write("Medium");
            break;
          case 10:
          case 11:
            c->Write("Medium-high");
            break;
          case 12:
          case 13:
            c->Write("High");
          }
          c->Write("\nProcessing time:    ");
          ToString(((Process *)obj)->GetProcessingTime(), buf);
          c->Write(buf);
          c->Write(" milliseconds");
          c->Write("\nMemory Usage:       ");
          ToString((((Process *)obj)->GetMemoryUsage()) / 1024, buf);
          c->Write(buf);
          c->Write(" kb\n");
          break;
        case THREAD:
          c->Write("Priority:           ");
          switch (((Thread *)obj)->GetPriority()) {
          case -31:
            c->Write("Idle");
            break;
          case -4:
          case -3:
            c->Write("Low");
            break;
          case -2:
          case -1:
            c->Write("Low-medium");
            break;
          case 0:
          case 1:
            c->Write("Medium");
            break;
          case 2:
          case 3:
            c->Write("Medium-high");
            break;
          case 4:
            c->Write("High");
            break;
          }
          c->Write("\nProcessing time:   ");
          ToString(((Thread *)obj)->GetProcessingTime(), buf);
          c->Write(buf);
          c->Write(" milliseconds\n");
          break;
        case TIMER:
          c->Write("Time remaining:   ");
          ToString(((Timer *)obj)->GetTimeRemaining(), buf);
          c->Write(buf);
          c->Write(" milliseconds\n");
          break;
        default:;
        }

        int size = obj->GetSize();
        if (size != -1) {
          PadString("Size: ", buf3, 20);
          c->Write(buf3);
          ToString(size, buf);
          c->Write(buf);
          c->Write(" bytes\n");
        }

        obj->ResetAttributes();
        AttributeType type;
        type = obj->GetNextAttribute(buf, buf2, 1024);
        while (type != ATTR_NOT_FOUND) {
          // if (buf[0] != '$')
          {
            ConcatenateString(buf, ": ", 256);
            PadString(buf, buf3, 20);
            c->Write(buf3);
            if (type == INTEGER) {
              ToString(*buf2, buf);
              c->Write(buf);
            }
            if (type == BOOLEAN) {
              if (*buf2)
                c->Write("True");
              else
                c->Write("False");
            }
            if (type == STRING) {
              c->Write(buf2);
            }
            c->Write("\n");
            buf2 = oldBuf2;
          }
          type = obj->GetNextAttribute(buf, buf2, 1024);
        }
        c->Write("\n");
      }
    }
  }
}
