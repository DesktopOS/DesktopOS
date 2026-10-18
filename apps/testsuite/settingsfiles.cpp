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
#include <string>
#include <sys/stat.h>
#include <unistd.h>

// /etc and /usr as programs that read them directly find them: the fixed files the C library's own
// databases agree with, the generated names, and the zone files by the path POSIX programs look
// under. Not the exact set of names, which grows as ports need more. The zone a generated name
// follows is checked as it changes in useTimeZones. See services/files.md#posix-names.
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
} // namespace
} // namespace desktop::settings_files_test

int useSettingsFiles() {
  using namespace desktop::settings_files_test;
  Checks checks;
  mount(checks);
  databases(checks);
  links(checks);
  return checks.failures;
}
