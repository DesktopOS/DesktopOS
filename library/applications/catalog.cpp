/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Application catalog
 **********************************************************/
#include <applications/catalog.h>
#include <applications/identity.h>

#include "manifest.h"
#include <algorithm>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem/name.h>
#include <map>
#include <media/streams.h>
#include <optional>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace desktop::applications {
namespace {

// What the names of the services that serve bar items start with; see library/bar/README.md.
constexpr std::string_view kBarPrefix = "bar.";

// Manifests are a few hundred bytes; a bundle's is untrusted, so one far larger is refused before
// it is read rather than parsed.
constexpr size_t kMaximumManifest = 64 * 1024;

// The entries programs keep for themselves are a few hundred bytes each, at most
// loader::KeptEntry::kPerApplication for each program.
constexpr size_t kMaximumKept = 4 * 1024 * 1024;

std::vector<std::string> listDirectory(const std::string &path) {
  std::vector<std::string> names;
  DIR *directory = ::opendir(path.c_str());
  if (!directory) {
    return names;
  }

  while (auto *entry = ::readdir(directory)) {
    std::string_view name = entry->d_name;
    if ((name != ".") && (name != "..")) {
      names.emplace_back(name);
    }
  }
  ::closedir(directory);
  return names;
}

bool isFile(const std::string &path) {
  struct stat information{};
  return (::stat(path.c_str(), &information) == 0) && S_ISREG(information.st_mode);
}

bool exists(const std::string &path) {
  struct stat information{};
  return ::stat(path.c_str(), &information) == 0;
}

bool isDirectory(const std::string &path) {
  struct stat information{};
  return (::stat(path.c_str(), &information) == 0) && S_ISDIR(information.st_mode);
}

// False if the file is missing, unreadable or larger than `limit`; `missing` says which.
bool readFile(const std::string &path, std::string &text, bool &missing,
              size_t limit = kMaximumManifest) {
  missing = false;
  const int descriptor = ::open(path.c_str(), O_RDONLY);
  if (descriptor < 0) {
    missing = true;
    return false;
  }

  text.clear();
  char buffer[4096];
  bool ok = true;
  for (;;) {
    auto count = ::read(descriptor, buffer, sizeof(buffer));
    if (count < 0) {
      ok = false;
      break;
    }
    if (count == 0) {
      break;
    }
    text.append(buffer, static_cast<size_t>(count));
    if (text.size() > limit) {
      ok = false;
      break;
    }
  }
  ::close(descriptor);
  return ok;
}

bool isJson(std::string_view name) { return (name.size() > 5) && name.ends_with(".json"); }

void addEntries(const loader::Application &application, const std::string &program,
                const std::string &path, const std::string &bundle, std::vector<Entry> &into) {
  for (const auto &launch : application.launch) {
    into.push_back({
        .name = launch.name,
        .program = program,
        .path = path,
        .arguments = launch.arguments,
        .keywords = launch.keywords,
        .icon = launch.icon,
        .bundle = bundle,
    });
  }
}

void addHandler(const loader::Application &application, const std::string &program,
                const std::string &path, const std::string &bundle, std::vector<Handler> &into) {
  if (application.opens.types.empty() && application.opens.schemes.empty()) {
    return;
  }
  into.push_back({
      .name = loader::shownName(application, program),
      .program = program,
      .path = path,
      .bundle = bundle,
      .types = application.opens.types,
      .schemes = application.opens.schemes,
      .related = application.opens.related,
  });
}

// A bundle's media extension, if its manifest's `media` section declares one, keeping the names the
// system knows apart from those it does not, which are each a problem too.
void addExtension(const loader::Application &application, const loader::Media &media,
                  const std::string &program, const std::string &path, const std::string &bundle,
                  std::vector<Extension> &extensions, std::vector<std::string> &problems) {
  if (media.empty()) {
    return;
  }
  Extension extension{
      .name = loader::shownName(application, program),
      .program = program,
      .path = path,
      .bundle = bundle,
  };
  for (const auto &type : media.reads) {
    if (media::isContainerType(type)) {
      extension.reads.push_back(type);
    } else {
      extension.unknown.push_back(type);
      problems.push_back(bundle + " reads " + type + ", which is no container the system knows.");
    }
  }
  for (const auto &codec : media.decodes) {
    if (media::codecNamed(codec) != media::Codec::kUnknown) {
      extension.decodes.push_back(codec);
    } else {
      extension.unknown.push_back(codec);
      problems.push_back(bundle + " decodes " + codec + ", which is no codec the system knows.");
    }
  }
  extensions.push_back(std::move(extension));
}

// A bundle's tunnel provider, if its manifest has a `tunnel` section and it declares the use that
// providing one takes.
void addTunnel(const loader::Application &application, const loader::Tunnel &tunnel,
               const loader::Declaration &declaration, const std::string &path,
               const std::string &bundle, std::vector<TunnelProvider> &tunnels,
               std::vector<std::string> &problems) {
  if (!tunnel.provided) {
    return;
  }
  if (std::ranges::find(declaration.uses, loader::kTunnelUse) == declaration.uses.end()) {
    problems.push_back(bundle + " provides a tunnel but does not declare " +
                       std::string(loader::kTunnelUse) + ", which that takes.");
    return;
  }
  tunnels.push_back({
      .name = loader::shownName(application, declaration.program),
      .program = declaration.program,
      .path = path,
      .bundle = bundle,
      .arguments = tunnel.arguments,
  });
}

// What a bundle's manifest declares.
struct Manifest {
  loader::Declaration declaration;
  loader::Application application;
  loader::Media media;
  loader::Tunnel tunnel;
  loader::LinuxTool tool;
};

// Reads the manifest of the bundle `name` in `directory`. False for one without a manifest, which
// runs with the baseline and has no entries, and, adding to `problems`, for one whose manifest
// could not be read or that the Loader would refuse, since it could not be started from the
// launcher either. A single instance it could not claim is a problem too, and it runs as many times
// as it is opened.
bool readBundle(const std::string &directory, const std::string &name, Manifest &manifest,
                std::vector<std::string> &problems) {
  auto path = directory + '/' + std::string(kBundleManifest);
  std::string text;
  bool missing = false;
  if (!readFile(path, text, missing)) {
    if (!missing) {
      problems.push_back(path + " could not be read.");
    }
    return false;
  }

  std::string error;
  auto &[declaration, application, media, tunnel, tool] = manifest;
  if (!loader::parseManifest(text, declaration, error) ||
      !loader::checkBundleDeclaration(declaration, name, error) ||
      !loader::parseApplication(text, application, error) ||
      !loader::parseMedia(text, media, error) || !loader::parseTunnel(text, tunnel, error) ||
      !loader::parseLinuxTool(text, tool, error) ||
      (tool.provided && !loader::checkLinuxTool(declaration, application, media, tunnel, error))) {
    problems.push_back(path + " is not a bundle manifest: " + error + ".");
    return false;
  }
  if (!loader::checkInstances(declaration, application, error)) {
    problems.push_back(path + " " + error + ", so it runs as many times as it is opened.");
    application.single = false;
  }
  return true;
}

template <typename Named> bool lessByName(const Named &left, const Named &right) {
  auto lower = [](unsigned char character) {
    return ((character >= 'A') && (character <= 'Z')) ? character + ('a' - 'A') : character;
  };
  auto compared = std::lexicographical_compare_three_way(
      left.name.begin(), left.name.end(), right.name.begin(), right.name.end(),
      [&](char a, char b) { return lower(a) <=> lower(b); });
  if (compared != 0) {
    return compared < 0;
  }
  if (left.name != right.name) {
    return left.name < right.name;
  }
  return left.path < right.path;
}

// Reads the manifest of the installed bundle whose program is at `application`, in any case, as it
// is now, and its name as it is spelled. False if there is none.
bool readInstalled(const Catalog &catalog, std::string_view application, std::string &name,
                   Manifest &manifest) {
  if (!application.starts_with('/')) {
    return false;
  }
  for (auto &listed : listDirectory(catalog.roots().user)) {
    auto directory = catalog.roots().user + '/' + listed;
    auto program = directory + '/' + listed;
    if (!filesystem::sameName(program, application) || !isDirectory(directory) ||
        !isFile(program) || catalog.reserved(listed)) {
      continue;
    }
    std::vector<std::string> problems;
    if (!readBundle(directory, listed, manifest, problems)) {
      return false;
    }
    name = std::move(listed);
    return true;
  }
  return false;
}

} // namespace

Catalog::Catalog(Roots roots) : roots_(std::move(roots)) {}

IconSource Catalog::iconOf(const Entry &entry) const {
  if (entry.icon.empty()) {
    return {};
  }
  if (!entry.kept.empty()) {
    return {roots_.kept + '/' + kKeptIcons + '/' + entry.icon + ".icons", kKeptIcon};
  }
  return {entry.bundle.empty() ? roots_.icons : entry.bundle + '/' + kBundleIcons, entry.icon};
}

std::string Catalog::nameOf(std::string_view application) const {
  application = application.substr(0, application.find(kEntrySeparator));
  if (application.starts_with('/')) {
    auto found = names_.find(application);
    return found == names_.end() ? std::string() : found->second;
  }
  for (const auto &[program, name] : systemNames_) {
    if (filesystem::sameName(program, application)) {
      return name;
    }
  }
  return {};
}

std::string Catalog::titleOf(std::string_view application) const {
  auto separator = application.find(kEntrySeparator);
  if (separator != std::string_view::npos) {
    if (const auto *entry = forProgram(application); entry && !entry->kept.empty()) {
      return entry->name;
    }
  }
  auto program = application.substr(0, separator);
  auto name = nameOf(program);
  return name.empty() ? std::string(program.substr(program.rfind('/') + 1)) : name;
}

const Entry *Catalog::forProgram(std::string_view application) const {
  if (auto separator = application.find(kEntrySeparator); separator != std::string_view::npos) {
    auto program = application.substr(0, separator);
    auto id = application.substr(separator + kEntrySeparator.size());
    for (const auto &entry : entries_) {
      if ((entry.kept == id) && (entry.bundle.empty() ? filesystem::sameName(entry.program, program)
                                                      : entry.path == program)) {
        return &entry;
      }
    }
    return forProgram(program);
  }

  const Entry *first = nullptr;
  for (const auto &entry : entries_) {
    if (!entry.kept.empty()) {
      continue;
    }
    auto same = entry.bundle.empty() ? filesystem::sameName(entry.program, application)
                                     : entry.path == application;
    if (!same) {
      continue;
    }
    if (!entry.icon.empty()) {
      return &entry;
    }
    if (!first) {
      first = &entry;
    }
  }
  return first;
}

bool Catalog::single(std::string_view application) const {
  return std::ranges::any_of(single_, [&](const std::string &named) {
    return named.starts_with('/') ? named == application : filesystem::sameName(named, application);
  });
}

bool Catalog::reserved(std::string_view name) const {
  return exists(roots_.system + '/' + std::string(name)) ||
         exists(roots_.tools + '/' + std::string(name)) ||
         exists(roots_.services + '/' + std::string(name));
}

bool Catalog::readSingle(std::string_view application) {
  readSystem();

  // A name is a system program's, and a path the installed bundle whose program it names, spelled
  // as it is, which is read as it is now.
  if (application.starts_with('/')) {
    std::string name;
    Manifest manifest;
    return readInstalled(*this, application, name, manifest) && manifest.application.single &&
           (application == roots_.user + '/' + name + '/' + name);
  }
  return std::ranges::any_of(systemSingle_, [&](const std::string &program) {
    return filesystem::sameName(program, application);
  });
}

std::optional<LinuxTool> Catalog::readLinuxTool(std::string_view application) const {
  std::string name;
  Manifest manifest;
  if (!readInstalled(*this, application, name, manifest) || !manifest.tool.provided) {
    return std::nullopt;
  }
  return LinuxTool{.program = name,
                   .path = roots_.user + '/' + name + '/' + name,
                   .image = std::move(manifest.tool.image),
                   .command = std::move(manifest.tool.command),
                   .desktop = std::move(manifest.tool.desktop),
                   .uses = std::move(manifest.declaration.uses)};
}

void Catalog::readSystem() {
  if (systemRead_) {
    return;
  }
  systemRead_ = true;
  for (const auto &name : listDirectory(roots_.manifests)) {
    if (!isJson(name)) {
      continue;
    }

    auto path = roots_.manifests + '/' + name;
    std::string text;
    bool missing = false;
    if (!readFile(path, text, missing)) {
      systemProblems_.push_back(path + " could not be read.");
      continue;
    }

    // The build checks every system manifest (library/loader.md#declared-use), so a failure here
    // is a volume that did not come from the build.
    loader::Declaration declaration;
    loader::Application application;
    std::string error;
    if (!loader::parseManifest(text, declaration, error) ||
        !loader::parseApplication(text, application, error)) {
      systemProblems_.push_back(path + " is not a manifest: " + error + ".");
      continue;
    }
    if (!loader::checkInstances(declaration, application, error)) {
      systemProblems_.push_back(path + " " + error + ", so it runs as many times as it is opened.");
      application.single = false;
    }

    for (const auto &service : declaration.services) {
      if (service.starts_with(kBarPrefix)) {
        barItems_.push_back(
            {service, std::ranges::contains(declaration.uses, loader::kInterruptUse)});
      }
    }
    systemNames_.emplace_back(declaration.program,
                              loader::shownName(application, declaration.program));

    if (application.launch.empty() && application.opens.types.empty() &&
        application.opens.schemes.empty() && !application.single) {
      continue;
    }

    auto program = roots_.system + '/' + declaration.program;
    if (!isFile(program)) {
      systemProblems_.push_back(path + " describes an application, but " + roots_.system +
                                " does not hold " + declaration.program + ".");
      continue;
    }
    addEntries(application, declaration.program, program, {}, system_);
    addHandler(application, declaration.program, program, {}, systemHandlers_);
    if (application.single) {
      systemSingle_.push_back(declaration.program);
    }
  }
  std::ranges::sort(barItems_, {}, &BarService::name);
}

void Catalog::readKept(const std::map<std::string, std::string> &installed,
                       std::vector<Entry> &entries, std::vector<Handler> &handlers,
                       std::vector<std::string> &problems) const {
  auto path = roots_.kept + '/' + kKeptEntries;
  std::string text;
  auto missing = false;
  if (!readFile(path, text, missing, kMaximumKept)) {
    if (!missing) {
      problems.push_back(path + " could not be read.");
    }
    return;
  }
  std::vector<loader::KeptEntry> kept;
  if (!loader::parseKeptEntries(text, kept, problems)) {
    problems.push_back(path + " does not hold kept entries.");
    return;
  }

  for (auto &entry : kept) {
    // An installed bundle's program by its path, or a system application by its name.
    std::string program;
    std::string path;
    std::string bundle;
    if (entry.application.starts_with('/')) {
      auto found = installed.find(entry.application);
      if (found == installed.end()) {
        continue;
      }
      program = found->second;
      path = entry.application;
      bundle = path.substr(0, path.rfind('/'));
    } else if ((entry.application.find('/') == std::string::npos) &&
               isFile(roots_.system + '/' + entry.application)) {
      program = entry.application;
      path = roots_.system + '/' + entry.application;
    } else {
      continue;
    }

    // A name means one thing in the launcher: no entry kept takes a system program's or entry's.
    auto taken =
        reserved(entry.launch.name) || std::ranges::any_of(system_, [&](const Entry &system) {
          return filesystem::sameName(system.name, entry.launch.name);
        });
    if (taken) {
      problems.push_back(entry.application + " keeps an entry named " + entry.launch.name +
                         ", which a program of the system's is called, so it is not listed.");
      continue;
    }
    if (!entry.opens.types.empty() || !entry.opens.schemes.empty()) {
      handlers.push_back({
          .name = entry.launch.name,
          .program = program,
          .path = path,
          .bundle = bundle,
          .types = std::move(entry.opens.types),
          .schemes = std::move(entry.opens.schemes),
          .kept = entry.id,
          .arguments = entry.launch.arguments,
      });
    }
    entries.push_back({
        .name = std::move(entry.launch.name),
        .program = std::move(program),
        .path = std::move(path),
        .arguments = std::move(entry.launch.arguments),
        .keywords = std::move(entry.launch.keywords),
        .icon = std::move(entry.launch.icon),
        .bundle = std::move(bundle),
        .kept = std::move(entry.id),
    });
  }
}

bool Catalog::read() {
  readSystem();

  std::vector<Entry> entries;
  std::vector<Handler> handlers;
  std::vector<Extension> extensions;
  std::vector<TunnelProvider> tunnels;
  std::vector<std::string> single;
  std::vector<std::string> problems = systemProblems_;
  std::vector<std::string> bundles;
  std::vector<std::string> directories;
  // Each installed bundle's program, by its path, with the name its manifest gives it.
  std::map<std::string, std::string> installed;
  std::map<std::string, std::string, std::less<>> names;

  for (const auto &name : listDirectory(roots_.user)) {
    auto directory = roots_.user + '/' + name;
    auto program = directory + '/' + name;
    if (!isDirectory(directory)) {
      continue;
    }
    directories.push_back(directory);
    if (!isFile(program)) {
      continue;
    }
    bundles.push_back(directory);
    if (reserved(name)) {
      problems.push_back(directory + " is named like a program of the system's, so it is not " +
                         "installed.");
      continue;
    }

    Manifest manifest;
    if (!readBundle(directory, name, manifest, problems)) {
      continue;
    }
    const auto &[declaration, application, media, tunnel, tool] = manifest;
    installed.emplace(program, declaration.program);
    names.emplace(program, loader::shownName(application, declaration.program));
    addEntries(application, declaration.program, program, directory, entries);
    addHandler(application, declaration.program, program, directory, handlers);
    addExtension(application, media, declaration.program, program, directory, extensions, problems);
    addTunnel(application, tunnel, declaration, program, directory, tunnels, problems);
    if (application.single) {
      single.push_back(program);
    }
  }

  // Linux (kLinux) has no program and is no bundle, but keeps entries for the applications in it.
  if (auto linuxPath = roots_.user + "/Linux"; isFile(linuxPath + "/Kernel")) {
    installed.emplace(linuxPath + "/Linux", "Linux");
    names.emplace(linuxPath + "/Linux", "Linux");
  }

  entries.insert(entries.end(), system_.begin(), system_.end());
  handlers.insert(handlers.end(), systemHandlers_.begin(), systemHandlers_.end());
  single.insert(single.end(), systemSingle_.begin(), systemSingle_.end());
  readKept(installed, entries, handlers, problems);

  // Stable, so that two kept entries of one program and one name stay in the order kept.
  std::ranges::stable_sort(entries, lessByName<Entry>);
  std::ranges::stable_sort(handlers, lessByName<Handler>);
  std::ranges::sort(bundles);
  std::ranges::sort(directories);

  std::ranges::sort(extensions, {}, &Extension::path);
  std::ranges::sort(tunnels, {}, &TunnelProvider::path);

  auto changed = (entries != entries_) || (handlers != handlers_) || (single != single_) ||
                 (extensions != extensions_) || (tunnels != tunnels_) || (names != names_);
  entries_ = std::move(entries);
  handlers_ = std::move(handlers);
  extensions_ = std::move(extensions);
  tunnels_ = std::move(tunnels);
  names_ = std::move(names);
  single_ = std::move(single);
  problems_ = std::move(problems);
  bundles_ = std::move(bundles);
  directories_ = std::move(directories);
  return changed;
}

} // namespace desktop::applications
