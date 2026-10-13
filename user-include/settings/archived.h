#pragma once

#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>
#include <exception>
#include <string>
#include <string_view>

// Reads settings domains from the boot archive, for programs that run before any volume is mounted:
// the Loader, the VFS and the Logger. They cannot reach /Desktop/Settings or /User, and the Loader
// cannot load libsettings, so they parse the archive's copy of the schema with the boost::json they
// already link.
//
// Only read-only domains may be read this way. Their values are their schema defaults, since a
// Store refuses files that set them; a domain that files could override would be read here without
// them. See library/settings.md.
namespace desktop::settings::archived {

// Archive paths, which are also where the system volume installs the same schemas.
inline constexpr std::string_view kBootDomain = "/Desktop/Settings/System/Boot.schema.json";
inline constexpr std::string_view kLogDomain = "/Desktop/Settings/System/Log.schema.json";

// Each top-level property's `default`, by property name. Properties without a default are omitted.
// False with `error` set if the text is not JSON, not an object schema, or not marked read-only.
inline bool defaults(std::string_view schema, boost::json::object &into, std::string &error) {
  boost::json::value document;
  try {
    document = boost::json::parse(boost::json::string_view(schema.data(), schema.size()));
  } catch (const std::exception &thrown) {
    error = std::string("the schema is not JSON: ") + thrown.what();
    return false;
  }

  const auto *object = document.if_object();
  const auto *readOnly = object ? object->if_contains("readOnly") : nullptr;
  if (!readOnly || !readOnly->is_bool() || !readOnly->get_bool()) {
    error = "the schema is not marked read only";
    return false;
  }

  const auto *properties = object->if_contains("properties");
  if (!properties || !properties->is_object()) {
    error = "the schema has no properties";
    return false;
  }

  into.clear();
  for (const auto &property : properties->get_object()) {
    const auto *node = property.value().if_object();
    if (const auto *fallback = node ? node->if_contains("default") : nullptr) {
      into[property.key()] = *fallback;
    }
  }
  return true;
}

} // namespace desktop::settings::archived
