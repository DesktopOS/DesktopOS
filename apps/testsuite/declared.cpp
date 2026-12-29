/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/spawn.h>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <spawn.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
#include <window.rpc.h>
#include <window/window.h>

// Declared use: a program opens only the baseline and what its manifest declares, and a device only
// if it declared the device's class, and makes executable memory only if it declared `jit`. Every
// launch is bounded by the launcher's authority, and a program without a manifest has that
// authority. Checked through AccessProbe, whose system manifest declares `stats`, `devices` and
// `open` with no scope, the network's two scopes and no `jit`, and copies of it as a bundle and at
// a plain path, each started from the suite, whose manifest grants nearly everything, and from
// AccessProbe. See library/loader.md#declared-use, #bounded-launches and #executable-memory.
namespace desktop::declared_test {
namespace {

// AccessProbe's exit codes; see apps/accessprobe/accessprobe.cpp.
constexpr int kAllowed = 0;
constexpr int kMissing = 2;
constexpr int kRefused = 13;

// What a launch that the Loader would not start reports, distinct from any exit code.
constexpr int kNotStarted = -1;

constexpr const char *kProbe = "/Desktop/Apps/AccessProbe";

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  void expect(int got, int wanted, const char *what) {
    if (got != wanted) {
      desktop::base::logError("Declared use: %s gave %d, wanted %d.", what, got, wanted);
      ++failures;
    }
  }
};

// Starts `program` with `arguments` and returns its exit code, or kNotStarted.
int run(const std::string &program, std::vector<const char *> arguments) {
  arguments.insert(arguments.begin(), program.c_str());
  arguments.push_back(nullptr);
  char *environment[] = {nullptr};
  pid_t child = -1;
  if (posix_spawn(&child, program.c_str(), nullptr, nullptr,
                  const_cast<char *const *>(arguments.data()), environment)) {
    return kNotStarted;
  }

  int status = 0;
  if ((waitpid(child, &status, 0) != child) || !WIFEXITED(status)) {
    return kNotStarted;
  }
  return WEXITSTATUS(status);
}

std::string read(const char *path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool write(const std::string &path, const std::string &bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  return bool(out.flush());
}

// The system's copy, under its catalog declaration.
void installed(Checks &checks) {
  checks.expect(run(kProbe, {"service", "stats"}), kAllowed, "a declared service");
  checks.expect(run(kProbe, {"service", "logger"}), kAllowed, "a baseline service");
  checks.expect(run(kProbe, {"service", "windows"}), kRefused, "an undeclared service");
  checks.expect(run(kProbe, {"service", "filesystem.desktopfs"}), kRefused,
                "a file system's service it did not declare");
  checks.expect(run(kProbe, {"list"}), kAllowed, "listing devices with no scope");
  checks.expect(run(kProbe, {"device", "block/0"}), kRefused, "a device of an undeclared class");
  checks.expect(run(kProbe, {"rescan"}), kRefused, "rescanning without the scope");
  checks.expect(run(kProbe, {"partition"}), kRefused,
                "partitioning a disk without volumes:partition");
  checks.expect(run(kProbe, {"entries"}), kRefused,
                "reading the firmware's boot entries without volumes:boot");
  checks.expect(run(kProbe, {"execute"}), kRefused, "making executable memory without jit");
  checks.expect(run(kProbe, {"logger", "levels"}), kRefused,
                "changing log levels without logger:levels");
  checks.expect(run(kProbe, {"logger", "read"}), kRefused,
                "reading the kernel's log without logger:read");
  checks.expect(run(kProbe, {"logger", "keep"}), kRefused,
                "keeping the log, as only the Loader may");

  // kill() of a running program it did not start needs loader:signal, which AccessProbe was not
  // given, while an ID naming no running program, a child it has collected among them, is ESRCH
  // whoever asks. See library/loader.md#ending-a-chosen-program.
  const auto suite = std::to_string(getpid());
  checks.expect(run(kProbe, {"kill", suite.c_str()}), kRefused,
                "asking to signal a program without loader:signal");
  checks.expect(run(kProbe, {"kill", "collected"}), kMissing,
                "signalling a child it collected, without loader:signal");

  // Names match ignoring case, as the file system matches them, so any spelling that starts the
  // program finds its declaration.
  checks.expect(run("/desktop/apps/accessprobe", {"service", "stats"}), kAllowed,
                "a declared service, with the program named in another case");
}

// Starts `program` from the installed AccessProbe, so that its launcher's authority is the probe's
// declaration.
int runFromProbe(const std::string &program, std::vector<const char *> arguments) {
  arguments.insert(arguments.begin(), {"run", program.c_str()});
  return run(kProbe, std::move(arguments));
}

// The clipboard is the focused program's. `program` reads it from a window of its own, which takes
// focus, and then again once a window of the suite's has taken it. The exit code is the second
// read's answer. See services/windows.md, Clipboard.
int clipboardBehind(const std::string &program) {
  auto pair = base::Channel::create();
  const char *arguments[] = {program.c_str(), "windows", "clipboard"};
  const char *environment[] = {nullptr};
  base::SpawnHandle handle{1, Handle(static_cast<uint64_t>(pair.second.release()))};
  base::SpawnRequest request;
  request.name = program.c_str();
  request.arguments = arguments;
  request.argumentCount = 3;
  request.environment = environment;
  request.handles = &handle;
  request.handleCount = 1;
  uint64_t child = 0;
  if (base::spawn(request, &child)) {
    return kNotStarted;
  }

  // Its first read done, a window here takes focus, and then it reads again.
  char byte = 0;
  bool told = false;
  for (int waited = 0; !told && (waited < 1000); ++waited) {
    size_t size = 1;
    size_t handles = 0;
    try {
      told = pair.first.tryRead(&byte, &size, nullptr, &handles);
    } catch (const std::exception &) {
      break;
    }
    if (!told) {
      usleep(10'000);
    }
  }

  base::Executor executor;
  window::Window focused(executor);
  if (told) {
    executor.spawn([](base::Executor &executor, window::Window &focused) -> base::Task {
      co_await focused.open("Clipboard check");
      executor.stop();
    }(executor, focused));
    executor.run();
    pair.first.write(&byte, 1);
  }

  uint64_t ended = 0;
  int status = 0;
  auto waited = base::waitFor(child, true, &ended, &status);
  focused.stop();
  executor.drain();
  focused.close();
  return (!waited && WIFEXITED(status)) ? WEXITSTATUS(status) : kNotStarted;
}

// A new window takes the focus only for a program a person is using (services/windows.md, Input).
// `program` holds the focus with a window of its own while `other`, a copy elsewhere and so another
// program, which it did not launch, opens one, given only `windows`, and reads the clipboard. The
// exit code is `other`'s answer.
int clipboardBeside(const std::string &program, const std::string &other) {
  auto pair = base::Channel::create();
  const char *arguments[] = {program.c_str(), "windows", "clipboard"};
  const char *environment[] = {nullptr};
  base::SpawnHandle handle{1, Handle(static_cast<uint64_t>(pair.second.release()))};
  base::SpawnRequest request;
  request.name = program.c_str();
  request.arguments = arguments;
  request.argumentCount = 3;
  request.environment = environment;
  request.handles = &handle;
  request.handleCount = 1;
  uint64_t child = 0;
  if (base::spawn(request, &child)) {
    return kNotStarted;
  }

  // Its first read done, it holds the focus until it is told to read again.
  char byte = 0;
  bool told = false;
  for (int waited = 0; !told && (waited < 1000); ++waited) {
    size_t size = 1;
    size_t handles = 0;
    try {
      told = pair.first.tryRead(&byte, &size, nullptr, &handles);
    } catch (const std::exception &) {
      break;
    }
    if (!told) {
      usleep(10'000);
    }
  }
  // Restricted to `windows`, since a copy at a plain path has the suite's windows:desktop, whose
  // windows always take the focus.
  auto beside =
      told ? run(other, {"launch", "--uses", "windows", "windows", "clipboard"}) : kNotStarted;
  if (told) {
    pair.first.write(&byte, 1);
  }

  uint64_t ended = 0;
  int status = 0;
  auto waited = base::waitFor(child, true, &ended, &status);
  if (waited || !WIFEXITED(status) || (WEXITSTATUS(status) != kAllowed)) {
    desktop::base::logError("Declared use: the program holding the focus could not read the "
                            "clipboard again.");
    return kNotStarted;
  }
  return beside;
}

// Runs `executor` until `holding` has heard that it has the focus, which goes back to it only once
// the compositor has reaped the window of a probe that took it, some time after the probe ends.
// Until then the focus is the ended window's, so a probe's new window would not take it and the
// suite's own clipboard reads would be refused. False if the window's input could not be read.
bool refocused(base::Executor &executor, window::Window &holding) {
  bool focused = false;
  executor.spawn(
      [](base::Executor &executor, window::Window &holding, bool &focused) -> base::Task {
        // The queue keeps every change in order, so the last one heard is the focus as it is now,
        // once a read has taken all that was waiting. A read waits for an event while none is.
        constexpr size_t kBatch = 64;
        std::vector<window::Event> events;
        bool heard = false;
        do {
          if (!co_await holding.input(events)) {
            break;
          }
          for (const auto &event : events) {
            if (event.kind == window::Input::kFocused) {
              heard = true;
            } else if (event.kind == window::Input::kUnfocused) {
              heard = false;
            }
          }
        } while (!heard || events.size() >= kBatch);
        focused = heard;
        executor.stop();
      }(executor, holding, focused));
  executor.run();
  return focused;
}

// Copies of the same image elsewhere, which do not borrow the system's declaration.
void elsewhere(Checks &checks, const std::string &root, const std::string &image) {
  // A plain path: no manifest, so its launcher's authority, whatever the program is called.
  const auto loose = root + "/AccessProbe";
  if (!write(loose, image) || chmod(loose.c_str(), 0755)) {
    desktop::base::logError("Declared use: %s could not be written (errno %d).", loose.c_str(),
                            errno);
    ++checks.failures;
    return;
  }
  checks.expect(run(loose, {"service", "windows"}), kAllowed,
                "a program at a plain path, with what its launcher has");
  checks.expect(run(loose, {"execute"}), kAllowed,
                "making executable memory at a plain path, under a launcher with jit");
  checks.expect(run(loose, {"logger", "levels"}), kAllowed,
                "changing log levels at a plain path, under a launcher with logger:levels");

  // What only the desktop may do to the windows, and the clipboard, which only a program whose
  // window has focus may use: the copy restricts itself to `windows` with and without the scope.
  checks.expect(run(loose, {"launch", "--uses", "windows", "windows", "workspace"}), kRefused,
                "changing workspaces without windows:desktop");
  checks.expect(run(loose, {"launch", "--uses", "windows", "windows", "panel"}), kRefused,
                "making a panel without windows:desktop");
  checks.expect(run(loose, {"launch", "--uses", "windows", "windows", "overlay"}), kRefused,
                "making an overlay without windows:desktop");
  checks.expect(run(loose, {"launch", "--uses", "windows:desktop", "windows", "workspace"}),
                kAllowed, "changing workspaces with windows:desktop");
  checks.expect(run(loose, {"launch", "--uses", "windows:desktop", "windows", "trusted"}), kRefused,
                "making a trusted window with windows:desktop alone");
  checks.expect(run(loose, {"launch", "--uses", "windows:trusted", "windows", "trusted"}), kAllowed,
                "making a trusted window with windows:trusted");
  checks.expect(run(loose, {"launch", "--uses", "windows:desktop", "windows", "attend"}), kRefused,
                "waiting for a person at a window with windows:desktop alone");
  checks.expect(run(loose, {"launch", "--uses", "windows:trusted", "windows", "attend"}), kAllowed,
                "waiting for a person at a window with windows:trusted");
  checks.expect(run(loose, {"launch", "--uses", "windows:desktop", "windows", "automate"}),
                kRefused, "listing the windows with windows:desktop alone");
  checks.expect(run(loose, {"launch", "--uses", "windows:automate", "windows", "automate"}),
                kAllowed, "listing the windows with windows:automate");
  checks.expect(run(loose, {"launch", "--uses", "windows:desktop", "windows", "activate"}),
                kRefused, "letting a program bring a window forward with windows:desktop alone");
  checks.expect(run(loose, {"launch", "--uses", "windows:activate", "windows", "activate"}),
                kAllowed, "letting a program bring a window forward with windows:activate");
  checks.expect(run(loose, {"launch", "--uses", "windows", "windows", "history"}), kRefused,
                "reading the clipboard's history without windows:clipboard");
  checks.expect(run(loose, {"launch", "--uses", "windows:clipboard", "windows", "history"}),
                kAllowed, "reading the clipboard's history with windows:clipboard");
  checks.expect(run(loose, {"launch", "--uses", "windows:desktop", "windows", "screenshot"}),
                kRefused, "taking a screenshot with windows:desktop alone");
  checks.expect(run(loose, {"launch", "--uses", "windows:screenshots", "windows", "screenshot"}),
                kAllowed, "taking a screenshot with windows:screenshots");
  checks.expect(run(loose, {"launch", "--uses", "windows:desktop", "windows", "insert"}), kRefused,
                "typing into another program's window with windows:desktop alone");
  checks.expect(run(loose, {"launch", "--uses", "windows:insert", "windows", "insert"}), kAllowed,
                "typing into another program's window with windows:insert");
  checks.expect(run(loose, {"launch", "--uses", "windows:desktop", "windows", "bar"}), kRefused,
                "putting an item on the bar with windows:desktop alone");
  checks.expect(run(loose, {"launch", "--uses", "windows:bar", "windows", "bar"}), kAllowed,
                "putting an item on the bar with windows:bar");
  // The suite holds the focus, so a window of a program it launches takes it as it opens.
  {
    base::Executor executor;
    window::Window holding(executor);
    executor.spawn([](base::Executor &executor, window::Window &holding) -> base::Task {
      co_await holding.open("Declared use");
      executor.stop();
    }(executor, holding));
    executor.run();
    auto focused = [&] {
      if (!refocused(executor, holding)) {
        desktop::base::logError("Declared use: the suite's window did not have the focus again.");
        ++checks.failures;
      }
    };
    focused();
    checks.expect(run(loose, {"windows", "clipboard"}), kAllowed,
                  "reading the clipboard while a window of its own has focus");
    focused();
    checks.expect(clipboardBehind(loose), kRefused,
                  "reading the clipboard once another program's window has focus");
    const auto other = root + "/AccessProbeBeside";
    if (!write(other, image) || chmod(other.c_str(), 0755)) {
      desktop::base::logError("Declared use: %s could not be written (errno %d).", other.c_str(),
                              errno);
      ++checks.failures;
    }
    focused();
    checks.expect(clipboardBeside(loose, other), kRefused,
                  "reading the clipboard from a window that opened while a program that did not "
                  "launch it had the focus");

    // A file list is used again from the history only as the program that copied it may offer it
    // now: once that has ended, without the files, the paths' text kept. See services/windows.md,
    // Clipboard history.
    focused();
    checks.expect(run(loose, {"windows", "copyfiles"}), kAllowed,
                  "copying files from a window of its own");
    focused();
    bool dropped = false;
    executor.spawn(
        [](base::Executor &executor, window::Window &holding, bool &dropped) -> base::Task {
          auto opened = co_await base::openService(executor, "windows");
          if (opened.ok()) {
            base::rpc::Client transport(executor, opened.handles.service.take(),
                                        rpc::Compositor::kInterfaceId);
            rpc::Compositor::Client compositor(transport);
            transport.start();
            auto listing = compositor.clipboardHistoryRequest();
            listing.setSince(~uint64_t{0});
            auto listed = co_await listing.send();
            uint64_t copied = 0;
            if (listed.ok() && listed.results().getEntries().size() > 0) {
              auto newest = listed.results().getEntries()[0];
              copied = newest.getKind() == ::ClipboardEntryKind::FILES ? newest.getId() : 0;
            }
            auto use = compositor.useClipboardEntryRequest();
            use.setEntry(copied);
            std::vector<std::string> formats;
            std::string text;
            dropped = copied && (co_await use.send()).ok() &&
                      co_await holding.clipboardFormats(formats) &&
                      formats == std::vector<std::string>{"text/plain"} &&
                      co_await holding.readClipboard(text) && text == "/Desktop/Apps";
            transport.stop();
          }
          executor.stop();
        }(executor, holding, dropped));
    executor.run();
    checks.expect(dropped ? kRefused : kAllowed, kRefused,
                  "using again a file list copied by a program that has ended");

    holding.stop();
    executor.drain();
    holding.close();
  }
  checks.expect(runFromProbe(loose, {"service", "stats"}), kAllowed,
                "a program at a plain path, with what AccessProbe has");
  checks.expect(runFromProbe(loose, {"service", "windows"}), kRefused,
                "a program at a plain path, with more than AccessProbe has");
  checks.expect(runFromProbe(loose, {"execute"}), kRefused,
                "making executable memory at a plain path, under a launcher without jit");
  (void)unlink(loose.c_str());

  // A bundle, first without a manifest, then with each kind of manifest.
  const auto bundle = root + "/AccessBundle";
  const auto program = bundle + "/AccessBundle";
  const auto manifest = bundle + "/Manifest.json";
  const auto helpers = bundle + "/libexec";
  const auto helper = helpers + "/AccessProbe";
  auto remove = [&] {
    (void)unlink(helper.c_str());
    (void)rmdir(helpers.c_str());
    (void)unlink(manifest.c_str());
    (void)unlink(program.c_str());
    (void)rmdir(bundle.c_str());
  };

  // The volume keeps writes, so a run that stopped part way leaves its bundle behind.
  remove();
  if (mkdir(bundle.c_str(), 0755) || !write(program, image) || chmod(program.c_str(), 0755)) {
    desktop::base::logError("Declared use: the bundle could not be written (errno %d).", errno);
    ++checks.failures;
    return;
  }

  checks.expect(run(program, {"service", "windows"}), kAllowed,
                "a bundle without a manifest, with what its launcher has");
  checks.expect(runFromProbe(program, {"service", "windows"}), kRefused,
                "a bundle without a manifest, with more than AccessProbe has");
  checks.expect(run(program, {"service", "logger"}), kAllowed, "the baseline in a bundle");

  if (write(manifest, R"({"program": "AccessBundle", "uses": ["stats"]})")) {
    checks.expect(run(program, {"service", "stats"}), kAllowed, "a service a bundle declared");
    checks.expect(run(program, {"service", "windows"}), kRefused,
                  "a service a bundle did not declare");
    checks.expect(run(program, {"execute"}), kRefused,
                  "making executable memory in a bundle without jit");
    checks.expect(run(root + "/accessbundle/ACCESSBUNDLE", {"service", "stats"}), kAllowed,
                  "a service a bundle declared, with the bundle named in another case");

    // Another program inside the bundle, as a helper in a subdirectory, is the bundle's too.
    if (!mkdir(helpers.c_str(), 0755) && write(helper, image) && !chmod(helper.c_str(), 0755)) {
      checks.expect(run(helper, {"service", "stats"}), kAllowed,
                    "a service a bundle declared, from a helper inside it");
      checks.expect(run(helper, {"service", "windows"}), kRefused,
                    "a service a bundle did not declare, from a helper inside it");
    } else {
      desktop::base::logError("Declared use: the helper could not be written (errno %d).", errno);
      ++checks.failures;
    }
  }

  // A manifest is a ceiling, and the launcher's authority bounds it too.
  if (write(manifest, R"({"program": "AccessBundle", "uses": ["stats", "windows"]})")) {
    checks.expect(run(program, {"service", "windows"}), kAllowed,
                  "a service a bundle declared, from a launcher that has it");
    checks.expect(runFromProbe(program, {"service", "windows"}), kRefused,
                  "a service a bundle declared, from a launcher that does not have it");
    checks.expect(runFromProbe(program, {"service", "stats"}), kAllowed,
                  "a service a bundle declared, from AccessProbe, which has it");
  }

  if (write(manifest, R"({"program": "AccessBundle", "jit": true})")) {
    checks.expect(run(program, {"execute"}), kAllowed,
                  "making executable memory in a bundle that declared jit");
    checks.expect(runFromProbe(program, {"execute"}), kRefused,
                  "making executable memory in a bundle that declared jit, from AccessProbe");
  }

  // What only the system grants, a manifest naming another program, and one that does not parse
  // all stop the launch rather than run the program with less than it asked for.
  for (const char *refused : {R"({"program": "AccessBundle", "uses": ["devices:block"]})",
                              R"({"program": "AccessBundle", "uses": ["volumes"]})",
                              R"({"program": "AccessBundle", "uses": ["loader:end"]})",
                              R"({"program": "AccessProbe", "uses": ["stats"]})",
                              R"({"program": "AccessBundle", "uses": ["stats"], "x": 1})"}) {
    if (write(manifest, refused)) {
      checks.expect(run(program, {"service", "logger"}), kNotStarted, refused);
    }
  }

  remove();
}
} // namespace
} // namespace desktop::declared_test

// `root` is a writable directory on a volume programs can be started from.
int useDeclaredUse(const std::string &root) {
  using namespace desktop::declared_test;
  Checks checks;
  installed(checks);

  const auto image = read(kProbe);
  if (image.empty()) {
    desktop::base::logError("Declared use: %s could not be read.", kProbe);
    return checks.failures + 1;
  }

  const auto scratch = root + "/declared";
  (void)mkdir(scratch.c_str(), 0755);
  elsewhere(checks, scratch, image);
  (void)rmdir(scratch.c_str());
  return checks.failures;
}
