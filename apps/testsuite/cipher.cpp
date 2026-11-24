/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Test suite
 *   Desktop Core Program
 **********************************************************/
#include "../../services/desktopfs/cipher_vectors.h"

#include <base/log.h>

// desktopfs's cipher against its known answers on this machine's AES instructions, which differ by
// architecture: the build machine checks only its own (services/desktopfs/cipher_test.cpp).
int useCipher() {
  return desktop::filesystem::desktopfs::vectors::checkCipher(
      [](const char *what) { desktop::base::logError("Cipher: %s.", what); });
}
