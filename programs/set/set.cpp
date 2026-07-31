/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Set object attributes
 * Desktop Core Application
 ****************************************/

#include <desktop.h>
#include <string.h>
using namespace Desktop;

int main(int argc, char *argv[]) {
  Object *c = Open("/System/Devices/Console");
  char *buf = new char[1024];
  char *attrib;
  Object *obj;
  AttributeType type;
  int intAttrib = 0;

  if (argc < 3) {
    c->Write("Usage: set filename:attribute value\n");
    c->Write("Creates an attribute with the name 'attribute' and associates it with 'filename'. "
             "Then sets this "
             "attribute to contain 'value'. 'value' can be a string, number, true, or false. You "
             "can specify more than "
             "one file:attribute combination.\n\n");
  } else {
    ToUppercase(buf, argv[argc - 1]);
    if (!strcmp(buf, "TRUE") || !strcmp(buf, "FALSE")) {
      type = BOOLEAN;
    } else {
      intAttrib = ToInteger(argv[argc - 1]);
      if (intAttrib || (argv[argc - 1][0] == '0' && !argv[argc - 1][1]))
        type = INTEGER;
      else
        type = STRING;
    }

    for (int i = 1; i < argc - 1; i++) {
      attrib = SubString(argv[i], ':');
      if (!attrib || !attrib[1])
        c->Write("Must specify attribute name\n\n");
      else {
        attrib[0] = 0;
        attrib++;
        obj = Open(argv[i]);
        if (!obj) {
          c->Write("File not found: ");
          c->Write(argv[i]);
          c->Write("\n\n");
        } else {
          if (type == BOOLEAN) {
            if (!strcmp(buf, "TRUE"))
              obj->SetAttribute(attrib, (void *)true, BOOLEAN);
            else
              obj->SetAttribute(attrib, 0, BOOLEAN);
          } else if (type == INTEGER)
            obj->SetAttribute(attrib, (void *)intAttrib, INTEGER);
          else
            obj->SetAttribute(attrib, argv[argc - 1], STRING);
        }
      }
    }
  }
}
