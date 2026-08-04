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

// A bare newline goes out as a carriage return and a newline. The console treats the two
// characters separately, so callers that only ever send '\n' would otherwise reach a terminal on
// the other end of the port as a line feed with the column left where it was.
Export void debugWrite(const char *buffer, size_t length) {
  for (size_t i = 0; i < length; i++) {
    if ((buffer[i] == '\n') && (!i || (buffer[i - 1] != '\r'))) {
      serialWrite('\r');
    }

    serialWrite(buffer[i]);
  }
}

Export void debugPrintf(const char *filename, int line, const char *text, ...) {
  char message[256];
  snprintf(message, countof(message), "%s <%d>: ", filename, line);
  debugWrite(message, strlen(message));

  va_list args;
  va_start(args, text);
  vsprintf(message, text, args);
  va_end(args);

  debugWrite(message, strlen(message));
  debugWrite("\n", 1);
}

#else // DBG

// Both stay exported and callable with DBG off: the console mirrors through debugWrite
// unconditionally, and the driver that does it is a separate module that resolves the symbol out
// of the kernel at load time.
Export void debugWrite(const char *buffer, size_t length) {}

Export void debugPrintf(const char *filename, int line, const char *text, ...) {}

#endif
} // namespace desktop
