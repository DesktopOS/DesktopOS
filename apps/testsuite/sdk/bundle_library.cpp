/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Application bundle fixture library
 *   Desktop Test Suite
 **********************************************************/
#include <desktop/export.h>

// Built twice with the same soname, libbundlefixture.so: once for /Desktop/Libraries and once for
// the test bundle's Libraries directory, differing only in this answer. See bundle.cpp.
extern "C" Export int bundleFixtureAnswer() { return BUNDLE_FIXTURE_ANSWER; }
