/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <arpa/inet.h>
#include <base/log.h>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <netdb.h>
#include <pwd.h>
#include <spawn.h>
#include <string>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

// /etc and /usr as programs that read them directly find them: the fixed files the C library's own
// databases agree with, the generated names, the mount table, and the zone files by the path POSIX
// programs look under. Not the exact set of names, which grows as ports need more. The zone a
// generated name follows is checked as it changes in useTimeZones. See
// services/files.md#posix-names.
namespace desktop::settings_files_test {
namespace {

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      desktop::base::logError("/etc: %s (errno %d).", message, errno);
      ++failures;
    }
    return okay;
  }
};

// The whole of a file, or an empty string if it cannot be read.
std::string contents(const char *path) {
  std::string text;
  int file = open(path, O_RDONLY);
  if (file < 0) {
    return text;
  }

  char buffer[4096];
  ssize_t got;
  while ((got = read(file, buffer, sizeof(buffer))) > 0) {
    text.append(buffer, static_cast<size_t>(got));
  }
  close(file);
  return text;
}

// Whether `name` is listed in `path` with the d_type `type`.
bool listed(const char *path, const char *name, unsigned char type) {
  auto found = false;
  if (auto *directory = opendir(path)) {
    while (auto *entry = readdir(directory)) {
      found = found || (!strcmp(entry->d_name, name) && (entry->d_type == type));
    }
    closedir(directory);
  }
  return found;
}

void mount(Checks &checks) {
  struct stat settings = {};
  struct stat system = {};
  checks.check((stat("/etc", &settings) == 0) && S_ISDIR(settings.st_mode),
               "/etc is not a directory");
  checks.check((stat("/Desktop", &system) == 0) && (settings.st_dev != system.st_dev),
               "/etc is not a mount of its own");

  checks.check(listed("/etc", "passwd", DT_REG), "a fixed file is not listed");
  checks.check(listed("/etc", "localtime", DT_LNK), "a generated link is not listed");
  checks.check(listed("/etc", "timezone", DT_REG), "a generated file is not listed");

  struct stat passwd = {};
  struct stat zone = {};
  checks.check((stat("/etc/passwd", &passwd) == 0) && S_ISREG(passwd.st_mode) && passwd.st_size,
               "/etc/passwd is not a file");
  checks.check((stat("/etc/timezone", &zone) == 0) && S_ISREG(zone.st_mode) && zone.st_size,
               "/etc/timezone is not a file");
  checks.check(passwd.st_ino && zone.st_ino && (passwd.st_ino != zone.st_ino),
               "a fixed and a generated file share an identity");

  errno = 0;
  checks.check((open("/etc/nothing", O_RDONLY) < 0) && (errno == ENOENT),
               "opening a missing name did not fail with ENOENT");
  checks.check(open("/etc/made", O_WRONLY | O_CREAT, 0644) < 0, "a name was created in /etc");
  checks.check(open("/etc/passwd", O_WRONLY) < 0, "/etc/passwd opened for writing");
  checks.check(open("/etc/timezone", O_WRONLY) < 0, "/etc/timezone opened for writing");
  checks.check(unlink("/etc/timezone") < 0, "/etc/timezone was removed");
}

// The C library's databases read their own copies or /etc itself, and both agree.
void databases(Checks &checks) {
  // The version comes from one place, whichever way a program asks (building.md#releases).
  struct utsname system = {};
  if (checks.check((uname(&system) == 0) && system.release[0], "uname names no release")) {
    checks.check(
        contents("/etc/os-release").find("VERSION=\"" + std::string(system.release) + "\"\n") !=
            std::string::npos,
        "/etc/os-release and uname name different versions");
  }

  auto *user = getpwuid(getuid());
  if (checks.check(user != nullptr, "getpwuid found no user")) {
    auto line = std::string(user->pw_name) + ":";
    checks.check(contents("/etc/passwd").starts_with(line), "/etc/passwd names another user");
    checks.check(contents("/etc/shells").find(user->pw_shell) != std::string::npos,
                 "/etc/shells does not list the user's shell");
  }

  auto *ssh = getservbyname("ssh", "tcp");
  checks.check(ssh && (ntohs(static_cast<uint16_t>(ssh->s_port)) == 22),
               "getservbyname did not find ssh");
  auto *udp = getprotobyname("udp");
  checks.check(udp && (udp->p_proto == 17), "getprotobyname did not find udp");

  addrinfo hints = {};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_NUMERICHOST;
  addrinfo *found = nullptr;
  if (checks.check(getaddrinfo("127.0.0.1", "http", &hints, &found) == 0 && found,
                   "getaddrinfo did not take a service name")) {
    auto *address = reinterpret_cast<sockaddr_in *>(found->ai_addr);
    checks.check(ntohs(address->sin_port) == 80, "getaddrinfo's http is not port 80");
    freeaddrinfo(found);
  }
}

// The trust store and the zone files, by the paths ports look for them under, are the installed
// ones.
void links(Checks &checks) {
  struct stat named = {};
  struct stat installed = {};
  checks.check((stat("/etc/ssl/cert.pem", &named) == 0) &&
                   (stat("/Desktop/Data/ssl/cert.pem", &installed) == 0) &&
                   (named.st_dev == installed.st_dev) && (named.st_ino == installed.st_ino),
               "/etc/ssl/cert.pem is not the trust store");
  checks.check((stat("/usr/share/zoneinfo/Europe/Paris", &named) == 0) &&
                   (stat("/Desktop/Data/Zoneinfo/Europe/Paris", &installed) == 0) &&
                   (named.st_dev == installed.st_dev) && (named.st_ino == installed.st_ino),
               "/usr/share/zoneinfo is not the installed zones");

  // /etc/localtime always names a zone file under /usr/share/zoneinfo, and leads to it.
  char target[256] = {};
  auto length = readlink("/etc/localtime", target, sizeof(target) - 1);
  checks.check((length > 0) && std::string(target).starts_with("/usr/share/zoneinfo/"),
               "/etc/localtime does not name a zone file");
  checks.check((stat("/etc/localtime", &named) == 0) && S_ISREG(named.st_mode) &&
                   contents("/etc/localtime").starts_with("TZif"),
               "/etc/localtime does not lead to a zone file");
}
// /etc/mtab lists the namespace's mounts, and toybox finds a file's mount through it.
void mounts(Checks &checks) {
  auto table = "\n" + contents("/etc/mtab");
  auto system = table.find(" /Desktop ");
  checks.check((system != std::string::npos) &&
                   (table.substr(system, table.find('\n', system) - system).find(" ro ") !=
                    std::string::npos),
               "/etc/mtab does not list the system volume as read-only");
  checks.check(table.find("\netc /etc posix ro 0 0\n") != std::string::npos,
               "/etc/mtab does not list /etc");

  int ends[2];
  if (!checks.check(pipe(ends) == 0, "no pipe")) {
    return;
  }

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, ends[1], 1);
  const char *arguments[] = {"stat", "-c", "%m", "/Desktop/Data/Posix", nullptr};
  pid_t child = -1;
  auto error = posix_spawn(&child, "/Desktop/Tools/toybox", &actions, nullptr,
                           const_cast<char *const *>(arguments), nullptr);
  posix_spawn_file_actions_destroy(&actions);
  close(ends[1]);

  std::string output;
  if (checks.check(!error, "starting toybox failed")) {
    char buffer[256];
    ssize_t got;
    while ((got = read(ends[0], buffer, sizeof(buffer))) > 0) {
      output.append(buffer, static_cast<size_t>(got));
    }
    int status = 0;
    checks.check((waitpid(child, &status, 0) == child) && WIFEXITED(status) && !WEXITSTATUS(status),
                 "toybox stat failed");
  }
  close(ends[0]);

  if (!checks.check(output == "/Desktop\n", "toybox stat did not find the system volume's mount")) {
    desktop::base::logError("/etc: toybox stat wrote \"%s\".", output.c_str());
  }
}
} // namespace
} // namespace desktop::settings_files_test

// The generated files read by several threads at once, as a file manager listing /etc twice does,
// before anything else has used them: the first readers race PosixFs connecting to the services
// those files are made from.
int useSettingsFilesAtOnce() {
  using namespace desktop::settings_files_test;
  std::string resolvers[4];
  std::string mounts[4];
  std::vector<std::thread> readers;
  for (size_t index = 0; index < std::size(resolvers); ++index) {
    readers.emplace_back([&resolvers, &mounts, index] {
      resolvers[index] = contents("/etc/resolv.conf");
      mounts[index] = contents("/etc/mtab");
    });
  }

  Checks checks;
  for (size_t index = 0; index < readers.size(); ++index) {
    readers[index].join();
    checks.check(resolvers[index].starts_with("#"), "a concurrent read of resolv.conf failed");
    checks.check(mounts[index].find("etc /etc posix ") != std::string::npos,
                 "a concurrent read of mtab failed");
  }
  return checks.failures;
}

int useSettingsFiles() {
  using namespace desktop::settings_files_test;
  Checks checks;
  mount(checks);
  databases(checks);
  links(checks);
  mounts(checks);
  return checks.failures;
}
