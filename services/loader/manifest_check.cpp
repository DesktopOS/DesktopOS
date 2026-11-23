/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Build-time manifest check
 **********************************************************/

// Runs every manifest the build installs through the parser the system reads them with, so a
// mistake fails the build rather than the boot: the Loader refuses an installed catalog with a
// manifest that does not parse or conflicts with another, and the Device Manager and Vfs skip one.
// Each manifest's `application` section is checked too, though the system never refuses one for it,
// since the launcher would otherwise leave the program out with only a line in the log, and the
// types its `opens` names must be in the registry of file types, which would otherwise never match
// them. Each is named after its `program`, `<program>.json` as names match ignoring case, so the
// one directory they are installed in holds one per program and its names say whose each is; since
// programs are already refused when their names fold together, so are the files. A program in
// /Desktop/Tools has no `application` section, since the catalog lists applications only from
// /Desktop/Apps.
//
//   manifest-check --stamp <output> --types <registry> --installed <manifest>... --boot
//   <manifest>... --tools <program>...
//
// `--installed` names the manifests on the system volume and `--boot` those in the boot archive;
// `--tools` names the programs installed in /Desktop/Tools.
// Each set must form a catalog, and every boot manifest must be installed too, since the Loader
// requires each bootstrap declaration to be unchanged in the installed catalog. The stamp is
// written only when everything passes, which is what the build depends on.
#include "manifest.h"

#include <algorithm>
#include <applications/types.h>
#include <cstdio>
#include <filesystem/name.h>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::loader {
namespace {

bool readFile(const std::string &path, std::string &text) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return false;
  }
  text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return !file.bad();
}

// Parses each of `paths` and adds it to `catalog`, reporting every failure rather than the first.
bool check(const std::vector<std::string> &paths, const applications::Types &types,
           const std::vector<std::string> &tools, std::vector<Declaration> &catalog) {
  bool passed = true;
  for (const auto &path : paths) {
    std::string text;
    if (!readFile(path, text)) {
      std::fprintf(stderr, "%s: could not be read.\n", path.c_str());
      passed = false;
      continue;
    }

    Declaration declaration;
    std::string error;
    if (!parseManifest(text, declaration, error)) {
      std::fprintf(stderr, "%s: %s.\n", path.c_str(), error.c_str());
      passed = false;
      continue;
    }

    constexpr std::string_view kExtension = ".json";
    auto name = std::string_view(path).substr(path.rfind('/') + 1);
    if (!name.ends_with(kExtension) ||
        !filesystem::sameName(name.substr(0, name.size() - kExtension.size()),
                              declaration.program)) {
      std::fprintf(stderr, "%s: declares %s, so it is named %s%.*s.\n", path.c_str(),
                   declaration.program.c_str(), declaration.program.c_str(),
                   static_cast<int>(kExtension.size()), kExtension.data());
      passed = false;
    }

    Application application;
    if (!parseApplication(text, application, error) ||
        !checkInstances(declaration, application, error)) {
      std::fprintf(stderr, "%s: %s.\n", path.c_str(), error.c_str());
      passed = false;
    }
    auto describes = !application.launch.empty() || !application.opens.types.empty() ||
                     !application.opens.schemes.empty() || application.single;
    auto tool = std::ranges::any_of(tools, [&](const std::string &named) {
      return filesystem::sameName(named, declaration.program);
    });
    if (describes && tool) {
      std::fprintf(stderr,
                   "%s: describes an application, so %s is installed in /Desktop/Apps rather than "
                   "/Desktop/Tools.\n",
                   path.c_str(), declaration.program.c_str());
      passed = false;
    }

    if (!addDeclaration(std::move(declaration), catalog, error)) {
      std::fprintf(stderr, "%s: %s.\n", path.c_str(), error.c_str());
      passed = false;
    }
    for (const auto &type : application.opens.types) {
      if (!types.find(type)) {
        std::fprintf(stderr, "%s: opens %s, which the registry of file types does not have.\n",
                     path.c_str(), type.c_str());
        passed = false;
      }
    }
  }
  return passed;
}

int run(int argc, char **argv) {
  std::string stamp;
  std::string registry;
  std::vector<std::string> installed;
  std::vector<std::string> boot;
  std::vector<std::string> tools;
  std::vector<std::string> *list = nullptr;
  for (int index = 1; index < argc; ++index) {
    std::string_view argument = argv[index];
    if (argument == "--stamp" && (index + 1 < argc)) {
      stamp = argv[++index];
    } else if (argument == "--types" && (index + 1 < argc)) {
      registry = argv[++index];
    } else if (argument == "--installed") {
      list = &installed;
    } else if (argument == "--boot") {
      list = &boot;
    } else if (argument == "--tools") {
      list = &tools;
    } else if (list && !argument.starts_with("--")) {
      list->emplace_back(argument);
    } else {
      std::fprintf(stderr, "manifest-check: unexpected argument %s.\n", argv[index]);
      return 2;
    }
  }

  if (stamp.empty() || registry.empty()) {
    std::fprintf(stderr, "manifest-check: --stamp and --types are required.\n");
    return 2;
  }

  applications::Types types;
  std::string error;
  if (!types.read(registry, error)) {
    std::fprintf(stderr, "%s.\n", error.c_str());
    return 1;
  }

  std::vector<Declaration> installedCatalog;
  std::vector<Declaration> bootCatalog;
  bool passed = check(installed, types, tools, installedCatalog);
  passed = check(boot, types, tools, bootCatalog) && passed;

  for (const auto &declaration : bootCatalog) {
    bool found = false;
    for (const auto &candidate : installedCatalog) {
      if (candidate.program == declaration.program) {
        found = true;
        if (candidate != declaration) {
          std::fprintf(stderr,
                       "%s is declared differently in the boot archive and on the volume.\n",
                       declaration.program.c_str());
          passed = false;
        }
      }
    }
    if (!found) {
      std::fprintf(stderr, "%s is declared in the boot archive but not installed.\n",
                   declaration.program.c_str());
      passed = false;
    }
  }

  if (!passed) {
    return 1;
  }

  std::ofstream output(stamp, std::ios::trunc);
  output << installed.size() << " installed and " << boot.size() << " boot manifests checked\n";
  return output ? 0 : 1;
}
} // namespace
} // namespace desktop::loader

int main(int argc, char **argv) { return desktop::loader::run(argc, argv); }
