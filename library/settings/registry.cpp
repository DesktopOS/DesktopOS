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

// A bundle's schema, beside its program, and the directory a system application is installed in.
constexpr std::string_view kBundleSchema = "Settings.schema.json";

// An application's user layer, in its data directory.
constexpr std::string_view kApplicationSettings = "Settings.json";
constexpr std::string_view kSystemApplications = "/Desktop/Apps";
constexpr std::string_view kSystemPrefix = "/Desktop/";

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

bool isFile(const std::string &path) {
  struct stat status = {};
  return ::stat(path.c_str(), &status) == 0 && S_ISREG(status.st_mode);
}

// Names compared as the file system and the Loader compare them, ignoring case.
bool sameName(std::string_view left, std::string_view right) {
  return left.size() == right.size() &&
         std::equal(left.begin(), left.end(), right.begin(),
                    [](char a, char b) { return lower(a) == lower(b); });
}

// The entries of a directory, sorted, or none if it cannot be opened.
std::vector<std::string> listDirectory(const std::string &directory) {
  std::vector<std::string> entries;
  DIR *handle = ::opendir(directory.c_str());
  if (handle == nullptr) {
    return entries;
  }
  while (const dirent *entry = ::readdir(handle)) {
    const std::string_view name(entry->d_name);
    if (name != "." && name != "..") {
      entries.emplace_back(name);
    }
  }
  ::closedir(handle);
  std::sort(entries.begin(), entries.end());
  return entries;
}

// Every schema file below a directory, as extensionless paths relative to the system root, sorted
// so domain order does not depend on the filesystem. The plain .json files beside them hold values,
// not declarations, so only .schema.json files name domains. False only if the directory cannot be
// opened.
bool collectSchemas(const std::string &directory, const std::string &prefix,
                    std::vector<std::string> &into) {
  if (!isDirectory(directory)) {
    return false;
  }
  for (const auto &name : listDirectory(directory)) {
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

// A schema's text. A limit other than zero refuses a larger file.
bool readFile(const std::string &path, std::string &text, Diagnostic &error, size_t limit = 0) {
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
    if (limit != 0 && text.size() > limit) {
      error = {path, "is larger than a bundle's schema may be"};
      ::close(descriptor);
      return false;
    }
  }
  ::close(descriptor);
  return true;
}

// The schema a bundle in the bundles root carries for an application domain, or empty when the
// name is not apps.<program> or no such bundle has one.
std::string bundledSchema(const Roots &roots, std::string_view name) {
  std::vector<std::string_view> components;
  if (!split(name, '.', components) || components.size() != 2 || components[0] != "apps") {
    return {};
  }
  auto path = domain::pathFor(name);
  if (path.empty()) {
    return {};
  }
  auto candidate = join(join(roots.bundles, path.substr(path.find('/') + 1)), kBundleSchema);
  return isFile(candidate) ? candidate : std::string();
}

// A store for a domain whose schema is at `path`, kept at its defaults when its files will not
// load. Null only when the schema cannot be read or does not parse.
std::unique_ptr<Store> openAt(const Roots &roots, std::string_view name, const std::string &path,
                              size_t limit, Diagnostic &error) {
  std::string text;
  if (!readFile(path, text, error, limit)) {
    return nullptr;
  }
  Schema schema;
  if (!Schema::parse(text, schema, error)) {
    error.source = path;
    return nullptr;
  }
  auto store = std::make_unique<Store>(std::move(schema));
  if (!store->load(domain::filesFor(roots, name), error)) {
    Diagnostic defaults;
    if (!store->loadText({}, {}, defaults)) {
      return nullptr;
    }
  }
  return store;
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
  if (auto bundled = bundledSchema(roots, name); !bundled.empty()) {
    return bundled;
  }
  const auto path = pathFor(name);
  return path.empty() ? std::string() : join(roots.system, path + std::string(kSchemaExtension));
}

SettingsPaths filesFor(const Roots &roots, std::string_view name) {
  const auto path = pathFor(name);
  if (path.empty()) {
    return {};
  }
  const auto leaf = path + std::string(kSettingsExtension);

  // An application's own, in its data directory: Apps/Doom is State/Doom/Settings.json.
  constexpr std::string_view kApplications = "Apps/";
  const auto application = std::string_view(path).starts_with(kApplications) &&
                           (path.find('/', kApplications.size()) == std::string::npos);
  return {join(roots.system, leaf),
          application
              ? join(join(roots.state, path.substr(kApplications.size())), kApplicationSettings)
              : join(roots.user, leaf)};
}

bool forProgram(const Roots &roots, std::string_view path, Application &into) {
  const auto slash = path.rfind('/');
  if (slash == std::string_view::npos || slash == 0) {
    return false;
  }
  const auto program = path.substr(slash + 1);
  const auto directory = path.substr(0, slash);
  const auto component = nameFor(program);
  if (component.empty() || component.find('.') != std::string::npos) {
    return false;
  }
  const auto name = "apps." + component;
  if (sameName(directory, kSystemApplications)) {
    into = {name, join(roots.system, pathFor(name) + std::string(kSchemaExtension))};
    return true;
  }
  // A bundle is a directory named after its program, anywhere but the sealed volume.
  const auto parent = directory.substr(directory.rfind('/') + 1);
  if (directory.size() >= kSystemPrefix.size() &&
      sameName(directory.substr(0, kSystemPrefix.size()), kSystemPrefix)) {
    return false;
  }
  if (!sameName(parent, program)) {
    return false;
  }
  into = {name, join(std::string(directory), kBundleSchema)};
  return true;
}

std::unique_ptr<Store> openProgram(const Roots &roots, std::string_view path, Diagnostic &error) {
  Application application;
  if (!forProgram(roots, path, application)) {
    error = {std::string(path), "is not an application with a settings domain"};
    return nullptr;
  }
  const bool bundled = !application.schema.starts_with(roots.system);
  return openAt(roots, application.name, application.schema, bundled ? kMaximumBundleSchema : 0,
                error);
}

std::unique_ptr<Store> open(const Roots &roots, std::string_view name, Diagnostic &error) {
  const auto path = schemaFile(roots, name);
  if (path.empty()) {
    error = {std::string(name), "is not a usable domain name"};
    return nullptr;
  }
  const bool bundled = !path.starts_with(roots.system);
  return openAt(roots, name, path, bundled ? kMaximumBundleSchema : 0, error);
}

} // namespace domain

struct Registry::Impl {
  Impl(Roots roots, Scope scope) : roots(std::move(roots)), scope(scope) {}

  Roots roots;
  Scope scope;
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

Registry::Registry(Roots roots, Scope scope)
    : impl_(std::make_unique<Impl>(std::move(roots), scope)) {}
Registry::~Registry() = default;
Registry::Registry(Registry &&) noexcept = default;
Registry &Registry::operator=(Registry &&) noexcept = default;

const Roots &Registry::roots() const noexcept { return impl_->roots; }

bool Registry::load(std::vector<Diagnostic> &diagnostics) {
  impl_->names.clear();
  impl_->stores.clear();
  const auto &roots = impl_->roots;

  // The system's own settings are in the System directory; everything else in the system tree is
  // an application's.
  struct Found {
    std::string name;
    std::string schema;
    bool bundled = false;
  };
  std::vector<Found> found;
  std::vector<std::string> relative;
  const bool everything = impl_->scope == Scope::kEverything;
  const auto top = everything ? roots.system : join(roots.system, "System");
  if (!collectSchemas(top, everything ? std::string() : std::string("System"), relative)) {
    diagnostics.push_back(
        {top, std::string("could not read the settings tree: ") + std::strerror(errno)});
    return false;
  }
  for (const auto &entry : relative) {
    const auto name = domain::nameFor(entry);
    if (name.empty()) {
      diagnostics.push_back({entry, "is not a usable domain path"});
      continue;
    }
    found.push_back({name, join(roots.system, entry + std::string(kSchemaExtension))});
  }

  // A bundle's schema takes the place of a system application's of the same name, as the Loader
  // runs the bundle in its place.
  if (everything) {
    for (const auto &bundle : listDirectory(roots.bundles)) {
      const auto schema = join(join(roots.bundles, bundle), kBundleSchema);
      if (!isFile(schema)) {
        continue;
      }
      const auto component = domain::nameFor(bundle);
      if (component.empty() || component.find('.') != std::string::npos) {
        diagnostics.push_back({schema, "is in a bundle whose name is not a usable domain name"});
        continue;
      }
      const auto name = "apps." + component;
      auto existing = std::find_if(found.begin(), found.end(),
                                   [&](const Found &candidate) { return candidate.name == name; });
      if (existing != found.end()) {
        *existing = {name, schema, true};
      } else {
        found.push_back({name, schema, true});
      }
    }
  }

  for (const auto &[name, path, bundled] : found) {
    std::string text;
    Diagnostic error;
    if (!readFile(path, text, error, bundled ? domain::kMaximumBundleSchema : 0)) {
      diagnostics.push_back(std::move(error));
      continue;
    }
    Schema schema;
    if (!Schema::parse(text, schema, error)) {
      error.source = path;
      diagnostics.push_back(std::move(error));
      continue;
    }

    auto store = std::make_unique<Store>(std::move(schema));
    if (!store->load(domain::filesFor(roots, name), error)) {
      // Kept with its defaults rather than dropped: a domain with an unreadable file still has a
      // schema, so the GUI and CLI can describe and repair it.
      error.path = error.path.empty() ? name : name + "." + error.path;
      diagnostics.push_back(std::move(error));
      Diagnostic empty;
      if (!store->loadText({}, {}, empty)) {
        continue;
      }
    }
    for (auto ignored : store->ignored()) {
      ignored.path = name + "." + ignored.path;
      diagnostics.push_back(std::move(ignored));
    }
    impl_->names.push_back(name);
    impl_->stores.push_back(std::move(store));
  }
  return true;
}

void Registry::adopt(std::string name, std::unique_ptr<Store> store) {
  for (size_t index = 0; index < impl_->names.size(); ++index) {
    if (impl_->names[index] == name) {
      impl_->stores[index] = std::move(store);
      return;
    }
  }
  impl_->names.push_back(std::move(name));
  impl_->stores.push_back(std::move(store));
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
