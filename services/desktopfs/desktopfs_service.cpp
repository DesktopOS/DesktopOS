/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs as a service
 *   Desktop Core Program
 **********************************************************/
#include "desktopformat.h"

#include <filesystem/service.h>
#include <memory>

// desktopfs over anything that speaks the Block class.
//
// The whole of the program, for the reason services/fatfs/fatfs.cpp gives: what makes one
// format different from another is the Format it hands over, and everything else is shared.
int main(int, char *argv[], char *[]) {
  return desktop::filesystem::serve(
      "desktopfs", [] { return std::make_unique<desktop::filesystem::DesktopFormat>(); });
}
