/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Application settings fixture
 *   Desktop Test Suite
 **********************************************************/
#include <cstdlib>
#include <cstring>
#include <settings/registry.h>

// A bundle that keeps a setting of its own. It opens its domain the way an application does, from
// where the Loader says it was found, so it reads the schema installed beside it rather than one in
// the system tree, and exits with the setting's value: the schema's default, or what the user file
// says. With `save <n>` it sets the value to n and saves it instead, exiting 0 if it could. See
// useBundles in testsuite.cpp, apps/testsuite/opening.cpp and library/settings.md#domains.
int main(int argc, char *argv[], char *[]) {
  desktop::settings::Diagnostic error;
  auto store = desktop::settings::domain::openApplication(error);
  if (!store) {
    return 100;
  }
  if ((argc == 3) && !strcmp(argv[1], "save")) {
    return (store->set("answer", desktop::settings::Value(int64_t(atoi(argv[2]))), error) &&
            store->save(error))
               ? 0
               : 102;
  }
  const auto *answer = store->get("answer");
  return (answer && answer->isInteger()) ? static_cast<int>(answer->asInteger()) : 101;
}
