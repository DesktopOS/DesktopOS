#include <settings/state.h>

#include "files.h"

#include <settings/json.h>

namespace desktop::settings::state {

std::string file(std::string_view program, std::string_view leaf) {
  std::string path(kRoot);
  path.push_back('/');
  path.append(program);
  path.push_back('/');
  path.append(leaf);
  return path;
}

bool read(const std::string &path, Value &into, bool &missing, Diagnostic &error) {
  std::string text;
  if (!files::read(path, text, missing, error) || missing) {
    return false;
  }
  if (!parseJson(text, into, error)) {
    error.source = path;
    return false;
  }
  return true;
}

bool write(const std::string &path, const Value &value, Diagnostic &error) {
  std::string text;
  return formatJson(value, text, error) && files::write(path, text, error);
}

} // namespace desktop::settings::state
