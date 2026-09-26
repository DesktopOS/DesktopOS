/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Runtime loading fixture
 *   Desktop Test Suite
 **********************************************************/
#include <desktop/export.h>

// An object that needs the test plugin, opened after the plugin was opened on its own.
//
// Both are opened locally, so the plugin is in another open's group. Binding this object must still
// reach it, since a dependency is in scope however it came to be loaded.
extern "C" {
int pluginAnswer();

Export int dependentAnswer() { return pluginAnswer() + 1; }
}
