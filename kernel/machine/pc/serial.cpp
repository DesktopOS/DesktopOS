/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel serial debug support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/debug.h>

namespace desktop {

#ifdef DBG

static void serialWrite(char c) {
  // Wait for port to be ready.
  while (!(kernel::readPort8(0x3f8 + 5) & 0x20))
    ;

  kernel::writePort8(0x3f8, c);
}

Export void debugPrintf(const char *filename, int line, const char *text, ...) {
  char message[256];
  snprintf(message, countof(message), "%s <%d>: ", filename, line);

  {
    for (int i = 0; message[i]; i++) {
      serialWrite(message[i]);
    }

    va_list args;
    va_start(args, text);
    vsprintf(message, text, args);
    va_end(args);

    for (int i = 0; message[i]; i++) {
      serialWrite(message[i]);
    }

    serialWrite('\r');
    serialWrite('\n');
  }
}

#else // DBG

void debugPrintf(const char *filename, int line, const char *text, ...) {}

#endif
} // namespace desktop
