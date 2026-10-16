/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   FAT32 as a service
 *   Desktop Core Program
 **********************************************************/
#include "fatformat.h"

#include <filesystem/service.h>
#include <memory>

// FAT32 over anything that speaks the Block class.
//
// The whole of the program, because the whole of what makes one format different from another is
// the Format it hands over: opening the partition layer, probing, mounting and serving are the same
// in every one of them and live in library/filesystem.
int main(int, char *argv[], char *[]) {
  return desktop::filesystem::serve(
      "FAT32", [] { return std::make_unique<desktop::filesystem::FatFormat>(); });
}
