/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Application catalog tests
 **********************************************************/
#include <applications/catalog.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace desktop::applications {
namespace {

int failures = 0;

void expect(bool condition, const char *what) {
  if (!condition) {
    std::fprintf(stderr, "FAILED: %s\n", what);
    ++failures;
  }
}

void write(const std::string &path, const std::string &text) {
  const int descriptor = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if ((descriptor < 0) ||
      (::write(descriptor, text.data(), text.size()) != static_cast<ssize_t>(text.size()))) {
    std::fprintf(stderr, "Could not write %s.\n", path.c_str());
    std::exit(1);
  }
  ::close(descriptor);
}

void makeDirectory(const std::string &path) { ::mkdir(path.c_str(), 0700); }

// A bundle directory holding a program named after it, and a manifest if `manifest` is not empty.
void makeBundle(const Roots &roots, const std::string &name, const std::string &manifest) {
  makeDirectory(roots.user + '/' + name);
  write(roots.user + '/' + name + '/' + name, "program");
  if (!manifest.empty()) {
    write(roots.user + '/' + name + "/Manifest.json", manifest);
  }
}

bool hasProblem(const Catalog &catalog, const std::string &containing) {
  for (const auto &problem : catalog.problems()) {
    if (problem.find(containing) != std::string::npos) {
      return true;
    }
  }
  return false;
}

int run() {
  char base[] = "/tmp/applications-test-XXXXXX";
  if (!::mkdtemp(base)) {
    std::fprintf(stderr, "Could not make a directory.\n");
    return 1;
  }

  Roots roots{
      .manifests = std::string(base) + "/Manifests",
      .system = std::string(base) + "/Apps",
      .tools = std::string(base) + "/Tools",
      .services = std::string(base) + "/Services",
      .user = std::string(base) + "/User",
      .kept = std::string(base) + "/Policy",
  };
  makeDirectory(roots.manifests);
  makeDirectory(roots.system);
  makeDirectory(roots.services);
  write(roots.services + "/Network", "program");

  write(roots.system + "/Settings", "program");
  // The system's volume finds a program whatever the case of its name, as a Mac's does and a Linux
  // machine's does not, so those that bundles below are named like are here under that spelling
  // too.
  write(roots.services + "/network", "program");
  write(roots.system + "/settings", "program");
  write(roots.system + "/Terminal", "program");
  write(roots.system + "/ls", "program");
  roots.icons = std::string(base) + "/Apps.icons";
  write(
      roots.manifests + "/settings.json",
      R"({"program":"Settings","uses":["windows","open"],"application":{"instances":"single","launch":[
             {"name":"Settings","keywords":["preferences"],"icon":"settings"}]}})");
  write(roots.manifests + "/terminal.json",
        R"({"program":"Terminal","application":{"launch":[{"name":"terminal"},
             {"name":"Top","arguments":["--hold","top"]}],"opens":{"types":["text/plain"]}}})");
  write(roots.system + "/Viewer", "program");
  write(roots.manifests + "/viewer.json",
        R"({"program":"Viewer","application":{"opens":{"types":["image/*"],"schemes":["view"]}}})");
  write(roots.manifests + "/network.json", R"({"program":"Network","services":["network"]})");
  write(roots.manifests + "/wireless.json",
        R"({"program":"Wireless","services":["wireless","bar.wireless"]})");
  write(roots.manifests + "/power.json",
        R"({"program":"Power","services":["power","bar.battery","barometer"],
            "uses":["windows:interrupt"]})");
  write(roots.manifests + "/absent.json",
        R"({"program":"Absent","application":{"launch":[{"name":"Absent"}]}})");
  write(roots.manifests + "/notes.txt", "not a manifest");

  // Only system programs, before the user volume has an Apps directory.
  Catalog catalog(roots);
  expect(catalog.read(), "The first read reports a change.");
  const auto &entries = catalog.entries();
  expect(entries.size() == 3, "Each launch entry of a present system program is listed.");
  if (entries.size() == 3) {
    expect((entries[0].name == "Settings") && (entries[1].name == "terminal") &&
               (entries[2].name == "Top"),
           "Entries are in order of name, ignoring case.");
    expect(entries[0].path == roots.system + "/Settings", "A system entry starts the system's.");
    expect(entries[0].program == "Settings", "An entry names its program.");
    expect(entries[0].keywords == std::vector<std::string>{"preferences"} &&
               entries[0].icon == "settings" && entries[0].bundle.empty(),
           "A system entry carries its keywords and icon, and no bundle.");
    expect(entries[2].arguments == std::vector<std::string>{"--hold", "top"},
           "An entry carries its arguments.");
  }
  expect(hasProblem(catalog, "does not hold Absent"),
         "A manifest naming a program the system does not hold is reported.");
  expect(catalog.barItems() ==
             std::vector<BarService>{{"bar.battery", true}, {"bar.wireless", false}},
         "The services serving bar items are listed in order of name, with whether they may "
         "interrupt.");
  expect(!catalog.read(), "Reading again with nothing changed reports no change.");
  if (const auto *settings = catalog.forProgram("settings")) {
    expect(catalog.iconOf(*settings) == IconSource{roots.icons, "settings"},
           "A system program's icon is in the system's Apps set.");
  } else {
    expect(false, "A window's program finds its entry, ignoring case.");
  }
  expect(catalog.forProgram("Terminal") && catalog.forProgram("Terminal")->name == "terminal" &&
             catalog.iconOf(*catalog.forProgram("Terminal")) == IconSource{},
         "A program whose entries name no icon finds its first, with none.");
  expect(catalog.forProgram("ls") == nullptr, "A program with no entries finds none.");

  const auto &handlers = catalog.handlers();
  expect(handlers.size() == 2, "Each present system program that opens something is a handler.");
  if (handlers.size() == 2) {
    expect((handlers[0].name == "terminal") && (handlers[1].name == "Viewer"),
           "A handler is named by its first entry, or by its program, in order of name.");
    expect((handlers[0].types == std::vector<std::string>{"text/plain"}) &&
               (handlers[1].schemes == std::vector<std::string>{"view"}),
           "A handler carries what it opens.");
    expect((handlers[1].application() == "Viewer") &&
               (handlers[1].path == roots.system + "/Viewer"),
           "A system handler is known by its name and starts the system's program.");
  }
  expect(catalog.entries().size() == 3, "A program that only opens files has no entries.");
  expect(catalog.single("Settings") && catalog.single("settings") && !catalog.single("Terminal"),
         "A system program declaring a single instance is known by its name, ignoring case.");
  {
    Catalog unread(roots);
    expect(unread.readSingle("Settings") && unread.readSingle("settings") &&
               !unread.readSingle("Terminal") && unread.entries().empty(),
           "Asking about one application reads the system's manifests, and lists nothing.");
  }

  // Bundles.
  makeDirectory(roots.user);
  makeBundle(
      roots, "Doom",
      R"({"program":"Doom","uses":["windows","open"],"application":{"launch":[{"name":"Doom"}],
                 "opens":{"types":["application/x-doom"]},"instances":"single"}})");
  makeBundle(roots, "Viewer", R"({"program":"Viewer"})");
  makeBundle(roots, "network",
             R"({"program":"network","application":{"launch":[{"name":"My Network"}]}})");
  makeBundle(roots, "settings",
             R"({"program":"settings","application":{"launch":[{"name":"My Settings"}]}})");
  makeBundle(roots, "Plain", "");
  makeBundle(roots, "Lonely",
             R"({"program":"Lonely","uses":["windows"],"application":{"instances":"single",
                 "launch":[{"name":"Lonely"}]}})");
  makeBundle(roots, "Broken", R"({"program":"Broken","application":{"launch":[{"name":""}]}})");
  makeBundle(roots, "Greedy",
             R"({"program":"Greedy","uses":["volumes"],"application":{"launch":[{"name":"G"}]}})");
  makeDirectory(roots.user + "/Empty");
  write(roots.user + "/Loose", "a file, not a bundle");

  expect(catalog.read(), "Adding bundles reports a change.");
  std::vector<std::string> names;
  for (const auto &entry : catalog.entries()) {
    names.push_back(entry.name);
  }
  expect(names == std::vector<std::string>{"Doom", "Lonely", "Settings", "terminal", "Top"},
         "An installed bundle's entries are listed, and none of a bundle named like a system "
         "program or service, ignoring case, whose own stay.");
  expect(hasProblem(catalog, "/User/settings is named like a program of the system's") &&
             hasProblem(catalog, "/User/network is named like a program of the system's") &&
             hasProblem(catalog, "/User/Viewer is named like a program of the system's"),
         "A bundle named like a system program or service is reported as not installed.");
  names.clear();
  for (const auto &handler : catalog.handlers()) {
    names.push_back(handler.application());
  }
  expect(names == std::vector<std::string>{roots.user + "/Doom/Doom", "Terminal", "Viewer"},
         "A bundle's handler is known by its path, and the system's stay.");
  if (!catalog.entries().empty()) {
    const auto &doom = catalog.entries().front();
    expect((doom.path == roots.user + "/Doom/Doom") && (doom.bundle == roots.user + "/Doom"),
           "A bundle's entry starts the bundle's program.");
  }
  expect(catalog.forProgram(roots.user + "/Doom/Doom") != nullptr &&
             catalog.forProgram("Doom") == nullptr,
         "A bundle's program is found by its path, as the Loader names it.");
  expect(catalog.single(roots.user + "/Doom/Doom") && !catalog.single("Doom"),
         "A bundle declaring a single instance is known by its program's path.");
  expect(catalog.single("Settings") && !catalog.single(roots.user + "/settings/settings"),
         "A bundle named like a system program decides nothing for it, nor for itself.");
  expect(!catalog.single(roots.user + "/Lonely/Lonely") &&
             hasProblem(catalog, "declares a single instance but not `open`"),
         "A single instance that could not claim itself, declaring no `open`, runs as many.");

  // Asking about one application answers as single() does after a read, from its own manifest.
  const std::vector<std::string> asked = {"Settings",
                                          "settings",
                                          "Terminal",
                                          "Viewer",
                                          "Doom",
                                          roots.user + "/Doom/Doom",
                                          roots.user + "/doom/doom",
                                          roots.user + "/Lonely/Lonely",
                                          roots.user + "/Plain/Plain",
                                          roots.user + "/settings/settings",
                                          roots.user + "/Viewer/Viewer",
                                          roots.user + "/Broken/Broken",
                                          roots.user + "/Empty/Empty",
                                          roots.user + "/Absent/Absent",
                                          roots.system + "/Settings"};
  {
    Catalog unread(roots);
    auto agree = true;
    for (const auto &application : asked) {
      if (unread.readSingle(application) != catalog.single(application)) {
        std::fprintf(stderr, "readSingle(%s) differs from single().\n", application.c_str());
        agree = false;
      }
    }
    expect(agree, "Asking about one application answers as a read would.");
  }
  write(
      roots.user + "/Doom/Manifest.json",
      R"({"program":"Doom","uses":["windows","open"],"application":{"launch":[{"name":"Doom"}]}})");
  expect(!catalog.readSingle(roots.user + "/Doom/Doom") &&
             catalog.single(roots.user + "/Doom/Doom"),
         "Asking about one application reads its manifest as it is now, and changes no listing.");
  makeBundle(
      roots, "Doom",
      R"({"program":"Doom","uses":["windows","open"],"application":{"launch":[{"name":"Doom"}],
                 "opens":{"types":["application/x-doom"]},"instances":"single"}})");
  expect(hasProblem(catalog, "Broken/Manifest.json"), "An invalid section is reported.");
  expect(hasProblem(catalog, "Greedy/Manifest.json"),
         "A manifest the Loader would refuse for a bundle is reported.");
  expect(!hasProblem(catalog, "Plain"), "A bundle without a manifest is not a problem.");
  expect(catalog.bundles().size() == 8, "Only directories holding their program are bundles.");
  expect(catalog.directories().size() == 9, "Every directory is looked in, bundle or not.");

  // Whatever a bundle named like a system program declares, nothing changes.
  write(roots.user + "/settings/Manifest.json", R"({"program":"settings"})");
  expect(!catalog.read(), "A bundle named like a system program changes nothing.");

  // A media extension lists what the system knows of what it claims, and what it does not is a
  // problem.
  makeBundle(roots, "Codecs",
             R"({"program":"Codecs","media":{"reads":["video/x-msvideo","video/x-unheard"],
                 "decodes":["ac3","mpeg4-part2","sound-of-silence"]}})");
  catalog.read();
  const auto &extensions = catalog.extensions();
  expect(extensions.size() == 1 && extensions[0].name == "Codecs" &&
             extensions[0].path == roots.user + "/Codecs/Codecs" &&
             extensions[0].reads == std::vector<std::string>{"video/x-msvideo"} &&
             extensions[0].decodes == std::vector<std::string>{"ac3", "mpeg4-part2"} &&
             extensions[0].unknown ==
                 std::vector<std::string>{"video/x-unheard", "sound-of-silence"},
         "A media extension lists the containers and codecs it claims that the system knows.");
  expect(hasProblem(catalog, "video/x-unheard") && hasProblem(catalog, "sound-of-silence"),
         "A container or codec the system does not know is a problem.");

  // A tunnel provider is listed when it declares the use providing one takes.
  makeBundle(roots, "Vpn", R"({"program":"Vpn","uses":["network:internet","network:tunnel"],
                               "tunnel":{"arguments":["run"]}})");
  makeBundle(roots, "Careless", R"({"program":"Careless","tunnel":{}})");
  expect(catalog.read(), "A tunnel provider changes the catalog.");
  const auto &tunnels = catalog.tunnels();
  expect(tunnels.size() == 1 && tunnels[0].name == "Vpn" &&
             tunnels[0].path == roots.user + "/Vpn/Vpn" &&
             tunnels[0].arguments == std::vector<std::string>{"run"},
         "A tunnel provider is listed with what starts it.");
  expect(hasProblem(catalog, "Careless provides a tunnel"),
         "A tunnel provider that may not provide one is a problem.");

  // A Linux tool is read from its manifest, and one declaring what no guest has is not installed.
  makeBundle(roots, "Tool", R"({"program":"Tool","uses":["network:internet/example.com"],
                                "linux":{"image":"node:22","command":["npx","tool"],
                                         "desktop":"Inspect"}})");
  makeBundle(roots, "Greedy", R"({"program":"Greedy","uses":["keys:ssh"],
                                  "linux":{"image":"node:22","command":["npx"]}})");
  catalog.read();
  auto tool = catalog.readLinuxTool(roots.user + "/Tool/Tool");
  expect(tool && tool->program == "Tool" && tool->path == roots.user + "/Tool/Tool" &&
             tool->image == "node:22" && tool->command == std::vector<std::string>{"npx", "tool"} &&
             tool->desktop == "Inspect" &&
             tool->uses == std::vector<std::string>{"network:internet/example.com"},
         "A Linux tool is read with its image, its command, its profile and what it uses.");
  expect(catalog.readLinuxTool(roots.user + "/tool/TOOL") == tool,
         "A Linux tool is read by its path in any case, and named as it is spelled.");
  expect(!catalog.readLinuxTool(roots.user + "/Vpn/Vpn") && !catalog.readLinuxTool("terminal") &&
             !catalog.readLinuxTool(roots.user + "/Tool/Other") &&
             !catalog.readLinuxTool(roots.user + "/Greedy/Greedy"),
         "Nothing else is read as a Linux tool.");
  expect(hasProblem(catalog, "a Linux tool cannot use \"keys:ssh\""),
         "A Linux tool declaring what no guest has is a problem.");

  // A program is shown by its manifest's name, else its first launch entry's, else its own.
  makeBundle(roots, "mesh", R"({"program":"mesh","uses":["network:internet","network:tunnel"],
                                "application":{"name":"Mesh Network"},
                                "tunnel":{"arguments":[]}})");
  expect(catalog.read(), "A named tunnel provider changes the catalog.");
  auto mesh = std::ranges::find(catalog.tunnels(), "mesh", &TunnelProvider::program);
  expect(mesh != catalog.tunnels().end() && mesh->name == "Mesh Network" &&
             catalog.nameOf(roots.user + "/mesh/mesh") == "Mesh Network",
         "A tunnel provider is shown by its manifest's name.");
  expect(catalog.nameOf(roots.user + "/Vpn/Vpn") == "Vpn" &&
             catalog.nameOf(roots.user + "/Unknown/Unknown").empty(),
         "A program without a name is shown by its own, and one not installed by none.");

  // Entries programs keep for themselves: listed for an installed bundle or a system program, as
  // that program, with their own id and icon, but not as its own icon, and never under a system
  // program's or entry's name.
  makeDirectory(roots.kept);
  write(roots.kept + "/Entries.json", R"({"entries": [
      {"application": ")" + roots.user + R"(/Doom/Doom", "id": "web/mail",
       "launch": {"name": "Mail", "arguments": ["--app=mail"], "keywords": ["post"],
                  "icon": "0123abcd"},
       "opens": {"types": ["text/csv"], "schemes": ["mailto"]}},
      {"application": ")" + roots.user + R"(/Doom/Doom", "id": "web/related",
       "launch": {"name": "Related"}, "opens": {"types": ["video/mp4"], "related": ["srt"]}},
      {"application": ")" + roots.user + R"(/Doom/Doom", "id": "web/plain",
       "launch": {"name": "Plain Web"}},
      {"application": "Terminal", "id": "agent", "launch": {"name": "Agent Terminal",
       "arguments": ["--profile", "Agent"]}},
      {"application": ")" + roots.user + R"(/Doom/Doom", "id": "web/settings",
       "launch": {"name": "settings"}},
      {"application": ")" + roots.user + R"(/Doom/Doom", "id": "web/network",
       "launch": {"name": "Network"}},
      {"application": ")" + roots.user + R"(/Plain/Plain", "id": "loose",
       "launch": {"name": "Loose"}},
      {"application": ")" + roots.user + R"(/Gone/Gone", "id": "gone", "launch": {"name": "Gone"}},
      {"application": "Absent", "id": "absent", "launch": {"name": "Absent Entry"}},
      {"application": ")" + roots.user + R"(/Doom/Doom", "id": "", "launch": {"name": "No Id"}}
    ]})");
  expect(catalog.read(), "Kept entries arriving report a change.");
  const Entry *mail = nullptr;
  const Entry *agent = nullptr;
  names.clear();
  for (const auto &entry : catalog.entries()) {
    names.push_back(entry.name);
    mail = (entry.kept == "web/mail") ? &entry : mail;
    agent = (entry.kept == "agent") ? &entry : agent;
  }
  expect(names == std::vector<std::string>{"Agent Terminal", "Doom", "Lonely", "Mail", "Plain Web",
                                           "Settings", "terminal", "Top"},
         "A kept entry is listed for an installed bundle or system program, and none named like "
         "the system's, for a program not installed, or malformed.");
  expect(mail && (mail->path == roots.user + "/Doom/Doom") && (mail->program == "Doom") &&
             (mail->bundle == roots.user + "/Doom") &&
             (mail->arguments == std::vector<std::string>{"--app=mail"}) &&
             (mail->keywords == std::vector<std::string>{"post"}),
         "A bundle's kept entry opens the bundle's program with its arguments.");
  expect(mail &&
             catalog.iconOf(*mail) == IconSource{roots.kept + "/Entries/0123abcd.icons", "icon"},
         "A kept entry's icon is the set the Policy service keeps for it.");
  expect(agent && (agent->path == roots.system + "/Terminal") && (agent->program == "Terminal") &&
             agent->bundle.empty(),
         "A system program's kept entry opens the system's program.");
  expect(catalog.forProgram(roots.user + "/Doom/Doom") &&
             catalog.forProgram(roots.user + "/Doom/Doom")->kept.empty() &&
             catalog.forProgram("Terminal") && catalog.forProgram("Terminal")->kept.empty(),
         "A program's own icon is never one of the entries it keeps.");
  expect(hasProblem(catalog, "keeps an entry named settings") &&
             hasProblem(catalog, "keeps an entry named Network") &&
             hasProblem(catalog, "kept entry's \"id\" is empty"),
         "A kept entry named like the system's, or malformed, is reported.");
  expect(catalog.forProgram(entryIdentity(roots.user + "/Doom/Doom", "web/mail")) == mail &&
             catalog.forProgram(entryIdentity("terminal", "agent")) == agent,
         "A window for a kept entry finds that entry, its program named as the Loader names it.");
  expect(
      mail && agent &&
          (catalog.titleOf(entryIdentity(roots.user + "/Doom/Doom", "web/mail")) == mail->name) &&
          (catalog.titleOf(entryIdentity("Terminal", "agent")) == agent->name) &&
          (catalog.titleOf(entryIdentity("Terminal", "gone")) == catalog.nameOf("Terminal")) &&
          (catalog.titleOf("/Volumes/Stick/Tool/Tool") == "Tool"),
      "An application is called by its entry's name, else its program's.");
  expect(catalog.forProgram(entryIdentity(roots.user + "/Doom/Doom", "web/gone")) ==
                 catalog.forProgram(roots.user + "/Doom/Doom") &&
             catalog.forProgram(entryIdentity("Terminal", "web/mail")) ==
                 catalog.forProgram("Terminal"),
         "A window for an entry its program does not keep finds the program's own.");
  const auto topEntry = std::ranges::find(catalog.entries(), "Top", &Entry::name);
  const auto doomEntry = std::ranges::find(catalog.entries(), "Doom", &Entry::name);
  expect(mail && (mail->identity() == entryIdentity(roots.user + "/Doom/Doom", "web/mail")) &&
             agent && (agent->identity() == entryIdentity("Terminal", "agent")) &&
             (topEntry != catalog.entries().end()) &&
             (topEntry->identity() == "Terminal --hold top") &&
             (doomEntry != catalog.entries().end()) &&
             (doomEntry->identity() == roots.user + "/Doom/Doom"),
         "A person's choices name an entry by its program and arguments, or by its id if kept.");
  const Handler *mailHandler = nullptr;
  for (const auto &handler : catalog.handlers()) {
    mailHandler = (handler.kept == "web/mail") ? &handler : mailHandler;
  }
  expect(mailHandler && (mailHandler->name == "Mail") &&
             (mailHandler->path == roots.user + "/Doom/Doom") &&
             (mailHandler->arguments == std::vector<std::string>{"--app=mail"}) &&
             (mailHandler->types == std::vector<std::string>{"text/csv"}) &&
             (mailHandler->schemes == std::vector<std::string>{"mailto"}) &&
             (mailHandler->application() == entryIdentity(roots.user + "/Doom/Doom", "web/mail")),
         "A kept entry that opens something is a handler of its own, named by the entry's "
         "identity, that opens its program with the entry's arguments.");
  expect(std::ranges::none_of(catalog.handlers(),
                              [](const Handler &handler) {
                                return (handler.kept == "web/plain") ||
                                       (handler.kept == "web/related");
                              }) &&
             hasProblem(catalog, "a kept entry opens no related files"),
         "A kept entry that opens nothing is no handler, and one naming related files is left "
         "out.");
  expect(!catalog.read(), "Reading kept entries again with nothing changed reports no change.");
  write(roots.kept + "/Entries.json", "not JSON");
  expect(catalog.read() && hasProblem(catalog, "does not hold kept entries"),
         "A file of kept entries that does not read lists none, and says so.");

  std::string command = std::string("rm -rf ") + base;
  std::system(command.c_str());

  if (failures) {
    std::fprintf(stderr, "%d application catalog checks failed.\n", failures);
  }
  return failures ? 1 : 0;
}
} // namespace
} // namespace desktop::applications

int main() { return desktop::applications::run(); }
