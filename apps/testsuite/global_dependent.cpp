/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Runtime loading fixture
 *   Desktop Test Suite
 **********************************************************/
#include <desktop/export.h>

// An object that needs the test plugin, opened RTLD_GLOBAL while the plugin is opened only locally,
// as libva opens its driver after a local open placed the libraries the driver needs. The plugin is
// in another open's group and not global, and binding this object must still reach it.
extern "C" {
int pluginAnswer();

Export int globalDependentAnswer() { return pluginAnswer() + 2; }
}
