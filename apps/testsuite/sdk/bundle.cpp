/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Application bundle fixture
 *   Desktop Test Suite
 **********************************************************/
#include <base/process.h>

// A program the suite runs from the system install and from bundles on the user volume, to show
// which libraries each is bound against. It exits with what libbundlefixture.so answers: the
// system's copy answers 1 and the copy in the test bundle answers 42. The same image is in all
// three places, so only the Loader's choice of libraries can make the answers differ.
//
// Built with the SDK, like everything in this directory; see meson.build. See useBundles in
// testsuite.cpp, and the bundle layout in library/loader.md.
extern "C" int bundleFixtureAnswer();

int main(int, char *[], char *[]) { return bundleFixtureAnswer(); }
