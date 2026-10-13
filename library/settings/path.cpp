#include <settings/path.h>

#include <algorithm>

namespace desktop::settings::path {
namespace {
bool special(char character) {
  return character == '.' || character == '"' || character == '[' || character == ']' ||
         character == '\\' || static_cast<unsigned char>(character) <= ' ';
}
} // namespace

bool split(std::string_view path, std::vector<std::string> &into) {
  into.clear();
  if (path.empty()) {
    return true;
  }
  size_t position = 0;
  while (true) {
    std::string name;
    if (position < path.size() && path[position] == '"') {
      ++position;
      while (true) {
        if (position == path.size()) {
          return false;
        }
        const char character = path[position++];
        if (character == '"') {
          break;
        }
        if (character == '\\') {
          if (position == path.size() || (path[position] != '"' && path[position] != '\\')) {
            return false;
          }
          name.push_back(path[position++]);
          continue;
        }
        name.push_back(character);
      }
    } else {
      const auto start = position;
      while (position < path.size() && !special(path[position])) {
        ++position;
      }
      if (position == start) {
        return false;
      }
      name.assign(path.substr(start, position - start));
    }
    into.push_back(std::move(name));
    if (position == path.size()) {
      return true;
    }
    if (path[position] != '.') {
      return false;
    }
    ++position;
  }
}

std::string component(std::string_view name) {
  if (!name.empty() && std::none_of(name.begin(), name.end(), special)) {
    return std::string(name);
  }
  std::string quoted = "\"";
  for (const char character : name) {
    if (character == '"' || character == '\\') {
      quoted.push_back('\\');
    }
    quoted.push_back(character);
  }
  quoted.push_back('"');
  return quoted;
}

std::string join(std::string_view path, std::string_view name) {
  if (path.empty()) {
    return component(name);
  }
  return std::string(path) + "." + component(name);
}

std::string join(const std::vector<std::string> &names) {
  std::string result;
  for (const auto &name : names) {
    result = join(result, name);
  }
  return result;
}

bool canonical(std::string_view path, std::string &into) {
  std::vector<std::string> names;
  if (!split(path, names)) {
    return false;
  }
  into = join(names);
  return true;
}

} // namespace desktop::settings::path
