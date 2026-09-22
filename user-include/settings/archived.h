#pragma once

#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>
#include <exception>
#include <string>
#include <string_view>

// Settings domains read out of the boot archive, by the programs that run before any volume is
// mounted: the Loader, the VFS and the Logger. They cannot reach /Desktop/Settings or /Home, and
// the Loader cannot load libsettings, so they parse the archive's copy of the schema with the
// boost::json they already link.
//
// Only a read-only domain may be read this way. Its schema defaults are its values, because a Store
// refuses any file that sets them; a domain that files could override would be answered here
// without them. See library/settings.md.
namespace desktop::settings::archived {

// Archive paths, which are also where the system volume installs the same schemas.
inline constexpr std::string_view kBootDomain = "/Desktop/Settings/System/Boot.json";
inline constexpr std::string_view kLogDomain = "/Desktop/Settings/System/Log.json";

// The `default` of each top-level property, keyed by property name. A property with no default is
// absent. False with `error` set when the text is not JSON, is not an object schema, or is not
// marked read only.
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
