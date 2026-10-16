/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Fixed-offset TLS rejection fixture
 *   Desktop Test Suite
 **********************************************************/
#include <desktop/export.h>

extern "C" {
Export thread_local int rejectedTlsValue __attribute__((tls_model("initial-exec"))) = 1;
Export int rejectedTlsRead() { return rejectedTlsValue; }
}
