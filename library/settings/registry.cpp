#include <settings/registry.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <settings/path.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace desktop::settings {
namespace {

constexpr std::string_view kSchemaExtension = ".schema.json";
constexpr std::string_view kSettingsExtension = ".json";

bool alphanumeric(char character) {
  return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
         (character >= '0' && character <= '9');
}

char upper(char character) {
  return (character >= 'a' && character <= 'z') ? static_cast<char>(character - 'a' + 'A')
                                                : character;
}

char lower(char character) {
  return (character >= 'A' && character <= 'Z') ? static_cast<char>(character - 'A' + 'a')
                                                : character;
}

// Splits on a separator, answering false when any component is empty. A domain name and its path
// have the same shape, so both go through this.
bool split(std::string_view text, char separator, std::vector<std::string_view> &into) {
  into.clear();
  if (text.empty()) {
    return false;
  }
  size_t start = 0;
  while (true) {
    const auto end = text.find(separator, start);
    const auto component = text.substr(start, end == std::string_view::npos ? end : end - start);
    if (component.empty()) {
      return false;
    }
    into.push_back(component);
    if (end == std::string_view::npos) {
      return true;
    }
    start = end + 1;
  }
}

// A component a name and a path can both hold: alphanumeric, not starting with a digit. The
// restriction keeps the two mappings total and reversible.
bool componentValid(std::string_view component) {
  if (component.empty() || (component.front() >= '0' && component.front() <= '9')) {
    return false;
  }
  return std::all_of(component.begin(), component.end(), alphanumeric);
}

std::string join(const std::string &directory, std::string_view leaf) {
  if (directory.empty()) {
    return std::string(leaf);
  }
  auto result = directory;
  if (result.back() != '/') {
    result.push_back('/');
  }
  result.append(leaf);
  return result;
}

bool isDirectory(const std::string &path) {
  struct stat status = {};
  return ::stat(path.c_str(), &status) == 0 && S_ISDIR(status.st_mode);
}

// Every schema file below a directory, as extensionless paths relative to the system root, sorted
// so domain order does not depend on the filesystem. The plain .json files beside them hold values,
// not declarations, so only .schema.json files name domains. False only if the directory cannot be
// opened.
bool collectSchemas(const std::string &directory, const std::string &prefix,
                    std::vector<std::string> &into) {
  DIR *handle = ::opendir(directory.c_str());
  if (handle == nullptr) {
    return false;
  }
  std::vector<std::string> entries;
  while (const dirent *entry = ::readdir(handle)) {
    const std::string_view name(entry->d_name);
    if (name == "." || name == "..") {
      continue;
    }
    entries.emplace_back(name);
  }
  ::closedir(handle);
  std::sort(entries.begin(), entries.end());

  for (const auto &name : entries) {
    const auto path = join(directory, name);
    const auto relative = prefix.empty() ? name : prefix + "/" + name;
    if (isDirectory(path)) {
      collectSchemas(path, relative, into);
      continue;
    }
    if (relative.size() > kSchemaExtension.size() &&
        std::string_view(relative).substr(relative.size() - kSchemaExtension.size()) ==
            kSchemaExtension) {
      into.push_back(relative.substr(0, relative.size() - kSchemaExtension.size()));
    }
  }
  return true;
}

bool readFile(const std::string &path, std::string &text, Diagnostic &error) {
  const int descriptor = ::open(path.c_str(), O_RDONLY);
  if (descriptor < 0) {
    error = {path, std::string("could not open schema: ") + std::strerror(errno)};
    return false;
  }
  text.clear();
  char buffer[4096];
  while (true) {
    const auto count = ::read(descriptor, buffer, sizeof(buffer));
    if (count == 0) {
      break;
    }
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      error = {path, std::string("could not read schema: ") + std::strerror(errno)};
      ::close(descriptor);
      return false;
    }
    text.append(buffer, static_cast<size_t>(count));
  }
  ::close(descriptor);
  return true;
}

// Appends every key the schema declares below a prefix, interior keys first, in schema order.
void collectKeys(const Value &node, const std::string &prefix, std::vector<std::string> &into) {
  const auto *properties = node.find("properties");
  if (properties == nullptr || !properties->isObject()) {
    return;
  }
  for (const auto &entry : properties->asObject()) {
    auto key = path::join(prefix, entry.first);
    into.push_back(key);
    collectKeys(entry.second, key, into);
  }
}

} // namespace

namespace domain {

std::string pathFor(std::string_view name) {
  std::vector<std::string_view> components;
  if (!split(name, '.', components)) {
    return {};
  }
  std::string path;
  for (const auto &component : components) {
    if (!componentValid(component)) {
      return {};
    }
    if (!path.empty()) {
      path.push_back('/');
    }
    path.push_back(upper(component.front()));
    path.append(component.substr(1));
  }
  return path;
}

std::string nameFor(std::string_view path) {
  std::vector<std::string_view> components;
  if (!split(path, '/', components)) {
    return {};
  }
  std::string name;
  for (const auto &component : components) {
    if (!componentValid(component)) {
      return {};
    }
    if (!name.empty()) {
      name.push_back('.');
    }
    name.push_back(lower(component.front()));
    name.append(component.substr(1));
  }
  return name;
}

std::string schemaFile(const Roots &roots, std::string_view name) {
  const auto path = pathFor(name);
  return path.empty() ? std::string() : join(roots.system, path + std::string(kSchemaExtension));
}

SettingsPaths filesFor(const Roots &roots, std::string_view name) {
  const auto path = pathFor(name);
  if (path.empty()) {
    return {};
  }
  const auto leaf = path + std::string(kSettingsExtension);
  return {join(roots.system, leaf), join(roots.user, leaf)};
}

std::unique_ptr<Store> open(const Roots &roots, std::string_view name, Diagnostic &error) {
  const auto path = schemaFile(roots, name);
  if (path.empty()) {
    error = {std::string(name), "is not a usable domain name"};
    return nullptr;
  }
  std::string text;
  if (!readFile(path, text, error)) {
    return nullptr;
  }
  Schema schema;
  if (!Schema::parse(text, schema, error)) {
    error.source = path;
    return nullptr;
  }

  auto store = std::make_unique<Store>(std::move(schema));
  if (!store->load(filesFor(roots, name), error)) {
    Diagnostic defaults;
    if (!store->loadText({}, {}, defaults)) {
      return nullptr;
    }
  }
  return store;
}

} // namespace domain

struct Registry::Impl {
  explicit Impl(Roots roots) : roots(std::move(roots)) {}

  Roots roots;
  std::vector<std::string> names;
  std::vector<std::unique_ptr<Store>> stores;

  Store *find(std::string_view name) const noexcept {
    for (size_t index = 0; index < names.size(); ++index) {
      if (names[index] == name) {
        return stores[index].get();
      }
    }
    return nullptr;
  }

  // The longest declared name that is a whole dotted prefix of the key, so a domain nested below
  // another takes only the keys beneath it. A domain name's components never need quotes, so once
  // the key is spelled canonically the name is a textual prefix of it.
  Store *owner(std::string_view written, std::string &relative) const noexcept {
    std::string key;
    if (!path::canonical(written, key)) {
      return nullptr;
    }
    Store *best = nullptr;
    size_t longest = 0;
    for (size_t index = 0; index < names.size(); ++index) {
      const auto &name = names[index];
      if (key.size() <= name.size() || key.compare(0, name.size(), name) != 0 ||
          key[name.size()] != '.' || name.size() < longest) {
        continue;
      }
      longest = name.size();
      best = stores[index].get();
    }
    if (best != nullptr) {
      relative = key.substr(longest + 1);
    }
    return best;
  }
};

Registry::Registry(Roots roots) : impl_(std::make_unique<Impl>(std::move(roots))) {}
Registry::~Registry() = default;
Registry::Registry(Registry &&) noexcept = default;
Registry &Registry::operator=(Registry &&) noexcept = default;

const Roots &Registry::roots() const noexcept { return impl_->roots; }

bool Registry::load(std::vector<Diagnostic> &diagnostics) {
  impl_->names.clear();
  impl_->stores.clear();

  std::vector<std::string> relative;
  if (!collectSchemas(impl_->roots.system, {}, relative)) {
    diagnostics.push_back({impl_->roots.system, std::string("could not read the settings tree: ") +
                                                    std::strerror(errno)});
    return false;
  }

  for (const auto &entry : relative) {
    const auto name = domain::nameFor(entry);
    if (name.empty()) {
      diagnostics.push_back({entry, "is not a usable domain path"});
      continue;
    }
    std::string text;
    Diagnostic error;
    if (!readFile(domain::schemaFile(impl_->roots, name), text, error)) {
      diagnostics.push_back(std::move(error));
      continue;
    }
    Schema schema;
    if (!Schema::parse(text, schema, error)) {
      error.source = domain::schemaFile(impl_->roots, name);
      diagnostics.push_back(std::move(error));
      continue;
    }

    auto store = std::make_unique<Store>(std::move(schema));
    if (!store->load(domain::filesFor(impl_->roots, name), error)) {
      // Kept with its defaults rather than dropped: a domain with an unreadable file still has a
      // schema, so the GUI and CLI can describe and repair it.
      error.path = error.path.empty() ? name : name + "." + error.path;
      diagnostics.push_back(std::move(error));
      Diagnostic empty;
      if (!store->loadText({}, {}, empty)) {
        continue;
      }
    }
    impl_->names.push_back(name);
    impl_->stores.push_back(std::move(store));
  }
  return true;
}

const std::vector<std::string> &Registry::domains() const noexcept { return impl_->names; }

Store *Registry::domain(std::string_view name) noexcept { return impl_->find(name); }
const Store *Registry::domain(std::string_view name) const noexcept { return impl_->find(name); }

Store *Registry::owner(std::string_view key, std::string &relative) noexcept {
  return impl_->owner(key, relative);
}

const Store *Registry::owner(std::string_view key, std::string &relative) const noexcept {
  return impl_->owner(key, relative);
}

const Value *Registry::get(std::string_view key) const noexcept {
  std::string relative;
  const auto *store = impl_->owner(key, relative);
  return store ? store->get(relative) : nullptr;
}

bool Registry::set(std::string_view key, Value value, Diagnostic &error) {
  std::string relative;
  auto *store = impl_->owner(key, relative);
  if (store == nullptr) {
    error = {std::string(key), "is not in any settings domain"};
    return false;
  }
  return store->set(relative, std::move(value), error) && store->save(error);
}

bool Registry::reset(std::string_view key, Diagnostic &error) {
  std::string relative;
  auto *store = impl_->owner(key, relative);
  if (store == nullptr) {
    error = {std::string(key), "is not in any settings domain"};
    return false;
  }
  return store->reset(relative, error) && store->save(error);
}

bool Registry::remove(std::string_view key, Diagnostic &error) {
  std::string relative;
  auto *store = impl_->owner(key, relative);
  if (store == nullptr) {
    error = {std::string(key), "is not in any settings domain"};
    return false;
  }
  return store->remove(relative, error) && store->save(error);
}

const Value *Registry::describe(std::string_view key) const noexcept {
  std::string relative;
  const auto *store = impl_->owner(key, relative);
  return store ? store->schema().node(relative) : nullptr;
}

std::vector<std::string> Registry::keys() const {
  std::vector<std::string> result;
  for (size_t index = 0; index < impl_->names.size(); ++index) {
    collectKeys(impl_->stores[index]->schema().document(), impl_->names[index], result);
  }
  return result;
}

} // namespace desktop::settings
