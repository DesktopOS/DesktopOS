/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pigweed's PW_ASSERT, for Sapphire
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include "pw_log/levels.h"
#include "pw_log/log.h"
#include "pw_log/options.h"
#include "pw_preprocessor/compiler.h"

// pw_assert_log's, naming the failure ASSERT as Pigweed's other backends do, which Sapphire's tests
// look for. Through the log facade, whose fatal level ends the program; see
// overrides/pw_log_backend/log_backend.h.
#define PW_ASSERT_HANDLE_FAILURE(condition_string)                                                 \
  do {                                                                                             \
    PW_HANDLE_LOG(PW_LOG_LEVEL_FATAL, PW_LOG_MODULE_NAME, PW_LOG_FLAGS,                            \
                  "ASSERT failed: " condition_string);                                             \
    PW_UNREACHABLE;                                                                                \
  } while (0)
