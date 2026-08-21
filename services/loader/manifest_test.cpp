/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Service manifest tests
 **********************************************************/
#include "manifest.h"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace {

int expectManifest(const char *text, desktop::SystemRights rights) {
  loader::Declaration declaration;
  std::string error;
  if (!loader::parseManifest(text, declaration, error)) {
    std::fprintf(stderr, "A valid manifest was refused: %s.\n", error.c_str());
    return 1;
  }

  if ((declaration.program != "Program") || (declaration.services.size() != 1) ||
      (declaration.services.front() != "service") || (declaration.system != rights)) {
    std::fprintf(stderr, "A valid manifest produced the wrong declaration.\n");
    return 1;
  }

  return 0;
}

int expectRefused(const char *text, const char *expected) {
  loader::Declaration declaration;
  std::string error;
  if (loader::parseManifest(text, declaration, error)) {
    std::fprintf(stderr, "An invalid manifest was accepted.\n");
    return 1;
  }

  if (error.find(expected) == std::string::npos) {
    std::fprintf(stderr, "A manifest failed with \"%s\", expecting \"%s\".\n", error.c_str(),
                 expected);
    return 1;
  }

  return 0;
}

loader::Declaration declaration(const char *program, const char *service) {
  loader::Declaration result;
  result.program = program;
  result.services.emplace_back(service);
  return result;
}
} // namespace

int main() {
  int failures = 0;
  failures += expectManifest(R"({"program":"Program","services":["service"]})",
                             desktop::SystemRights::kNone);
  failures += expectManifest(R"({"program":"Program","services":["service"],"system":[]})",
                             desktop::SystemRights::kNone);
  failures += expectManifest(
      R"({"program":"Program","services":["service"],"system":["physical-memory","contiguous-memory"]})",
      desktop::SystemRights::kCreatePhysicalPageset |
          desktop::SystemRights::kCreateContiguousPageset);

  failures +=
      expectRefused(R"({"program":"Program","services":["service"],"system":true})", "array");
  failures +=
      expectRefused(R"({"program":"Program","services":["service"],"system":[1]})", "strings");
  failures += expectRefused(R"({"program":"Program","services":["service"],"system":["unknown"]})",
                            "unknown");
  failures += expectRefused(
      R"({"program":"Program","services":["service"],"system":["physical-memory","physical-memory"]})",
      "repeated");
  failures +=
      expectRefused(R"({"program":"Program","services":["service","service"]})", "repeated");

  std::vector<loader::Declaration> declarations;
  std::string error;
  if (!loader::addDeclaration(declaration("First", "first"), declarations, error)) {
    std::fprintf(stderr, "The first declaration was refused: %s.\n", error.c_str());
    ++failures;
  }

  if (loader::addDeclaration(declaration("First", "second"), declarations, error) ||
      (error.find("program") == std::string::npos)) {
    std::fprintf(stderr, "A duplicate program was not refused.\n");
    ++failures;
  }

  if (loader::addDeclaration(declaration("Second", "first"), declarations, error) ||
      (error.find("service") == std::string::npos)) {
    std::fprintf(stderr, "A duplicate service was not refused.\n");
    ++failures;
  }

  if ((declarations.size() != 1) ||
      !loader::addDeclaration(declaration("Second", "second"), declarations, error)) {
    std::fprintf(stderr, "A non-conflicting declaration was refused.\n");
    ++failures;
  }

  return failures;
}
