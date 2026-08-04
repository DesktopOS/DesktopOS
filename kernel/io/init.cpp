/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   I/O initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/io.h>

namespace desktop::kernel::boot {

void initializeConsole() { Console = Object::open("/System/Devices/Console"); }

void initializeDriverDatabase(const char *configuration) {
  DriverDatabase = new json::Object();
  std::istringstream text(configuration);
  json::Reader::Read(*DriverDatabase, text);
}

void initializeIo() {
  KernelExecutable.processDynamic();
  Modules.push_back(KernelExecutable);
}
} // namespace desktop::kernel::boot
