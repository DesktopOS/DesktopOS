/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Which programs are applications of their own
 **********************************************************/
#pragma once
#include <filesystem/view.h>
#include <string_view>

namespace desktop::applications {

// Where bundles are installed, which no file view lets be written. See
// library/loader.md#installed-bundles.
inline constexpr std::string_view kInstalledBundles = "/User/Apps";

// Whether what services keep for an application, such as the files the powerbox gave it and its
// secrets in the key agent, is kept for `application`, as the Loader names a program to its
// services (Provider.connect): a program in the system, which it names by its catalog name, or one
// inside a bundle installed in /User/Apps. A program anywhere else is whatever was last written at
// its path, so what was kept for it would go to whatever replaced it.
inline bool keptFor(std::string_view application) {
  if (application.empty()) {
    return false;
  }
  if (!application.starts_with('/')) {
    return true;
  }
  return filesystem::view::checkPath(application) &&
         (filesystem::view::components(application).size() >
          filesystem::view::components(kInstalledBundles).size() + 1) &&
         filesystem::view::holds(kInstalledBundles, application);
}
} // namespace desktop::applications
