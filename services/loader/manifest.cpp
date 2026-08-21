/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Service manifests
 *   Desktop Loader
 **********************************************************/
#include "manifest.h"

#include <algorithm>
#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>
#include <utility>

namespace loader {
namespace {

// What a manifest may say. Anything else is refused by name, so that the error names the key rather
// than leaving a caller to work out why an attribute it wrote had no effect.
bool isKnownKey(std::string_view key) {
  return (key == "program") || (key == "services") || (key == "system");
}

bool isProgramName(std::string_view name) {
  return !name.empty() && (name != ".") && (name != "..") &&
         (name.find('/') == std::string_view::npos);
}

bool systemRight(std::string_view name, desktop::SystemRights &right) {
  if (name == "physical-memory") {
    right = desktop::SystemRights::kCreatePhysicalPageset;
    return true;
  }

  if (name == "contiguous-memory") {
    right = desktop::SystemRights::kCreateContiguousPageset;
    return true;
  }

  if (name == "interrupts") {
    right = desktop::SystemRights::kCreateInterrupt;
    return true;
  }

  return false;
}
} // namespace

bool parseManifest(const char *text, Declaration &declaration, std::string &error) {
  boost::json::value document;

  // The parse throws on anything malformed, which is every way a file can fail to be JSON at all.
  // Everything below it is this system's own shape rules, which are checked rather than thrown.
  try {
    document = boost::json::parse(text);
  } catch (const std::exception &thrown) {
    error = thrown.what();
    return false;
  }

  auto object = document.if_object();
  if (!object) {
    error = "a manifest is a JSON object";
    return false;
  }

  for (const auto &entry : *object) {
    if (!isKnownKey(entry.key())) {
      error = "unknown key \"" + std::string(entry.key()) + "\"";
      return false;
    }
  }

  // A caller may reuse its storage. Nothing from a previous document is part of this one, and a
  // failed parse never becomes a declaration because the Loader only adds successful results.
  declaration = Declaration();

  auto program = object->if_contains("program");
  if (!program || !program->is_string()) {
    error = "\"program\" is required and names a service program";
    return false;
  }

  declaration.program = program->get_string().c_str();
  if (!isProgramName(declaration.program)) {
    error = "\"program\" is not a single service name";
    return false;
  }

  auto services = object->if_contains("services");
  if (!services || !services->is_array()) {
    error = "\"services\" is required and is an array of names";
    return false;
  }

  for (const auto &name : services->get_array()) {
    if (!name.is_string()) {
      error = "\"services\" holds names, which are strings";
      return false;
    }

    declaration.services.emplace_back(name.get_string().c_str());
    if (declaration.services.back().empty()) {
      error = "a service name is empty";
      return false;
    }

    if (std::find(declaration.services.begin(), declaration.services.end() - 1,
                  declaration.services.back()) != declaration.services.end() - 1) {
      error = "service \"" + declaration.services.back() + "\" is repeated";
      return false;
    }
  }

  // A program declaring nothing is a program nothing can ask for, which is a manifest that meant to
  // say something and did not.
  if (declaration.services.empty()) {
    error = "\"services\" is empty";
    return false;
  }

  auto system = object->if_contains("system");
  if (system) {
    if (!system->is_array()) {
      error = "\"system\" is an array of rights";
      return false;
    }

    for (const auto &entry : system->get_array()) {
      if (!entry.is_string()) {
        error = "\"system\" holds right names, which are strings";
        return false;
      }

      auto name = std::string_view(entry.get_string().data(), entry.get_string().size());
      desktop::SystemRights right;
      if (!systemRight(name, right)) {
        error = "unknown system right \"" + std::string(name) + "\"";
        return false;
      }

      if (hasRights(declaration.system, right)) {
        error = "system right \"" + std::string(name) + "\" is repeated";
        return false;
      }

      declaration.system = declaration.system | right;
    }
  }

  return true;
}

bool addDeclaration(Declaration declaration, std::vector<Declaration> &declarations,
                    std::string &error) {
  for (const auto &existing : declarations) {
    if (existing.program == declaration.program) {
      error = "program \"" + declaration.program + "\" is already declared";
      return false;
    }

    for (const auto &service : declaration.services) {
      if (std::find(existing.services.begin(), existing.services.end(), service) !=
          existing.services.end()) {
        error = "service \"" + service + "\" is already declared";
        return false;
      }
    }
  }

  declarations.push_back(std::move(declaration));
  return true;
}
} // namespace loader
