/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Disk partition driver
 *   Desktop Core Driver
 **********************************************************/
#pragma once

namespace Drivers {
class DiskPartition {
public:
  DiskPartition(Kernel::DeviceRAII device);

  ///
  /// \brief Initialize driver.
  ///
  /// \param driver   : DiskPartition driver object.
  ///
  static void InitializeDriver(Kernel::DriverRAII driver);

  static void Notify(Kernel::DeviceRAII disk);

  long long Read(Kernel::IoRequest &request, char *buffer, long long length, long long start);

  long long Write(Kernel::IoRequest &request, const char *buffer, long long length,
                  long long start);

  static Kernel::DriverRAII driver_;

private:
  static char *bootSector_;
  static int bootSectorOffset_;
  Kernel::DeviceRAII disk_;
  long long size_;
  long long start_;
};
} // namespace Drivers