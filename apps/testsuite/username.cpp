/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/username.h>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// The user name: the one the user volume's label makes, as getpwuid(), getpwnam(), getgrgid(),
// getlogin_r(), /etc/passwd and /etc/group give it, followed as the label changes, and the default
// for a label that makes none. See services/storage.md#the-user-name.
namespace desktop::user_name_test {
namespace {
struct Checks {
  int failures = 0;

  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("User name check failed: %s (errno %d).", message, errno);
      ++failures;
    }
    return okay;
  }
};

std::string fromPasswd() {
  const auto *entry = getpwuid(getuid());
  return entry ? entry->pw_name : "";
}

std::string fromGroup() {
  const auto *entry = getgrgid(getgid());
  return entry ? entry->gr_name : "";
}

std::string fromLogin() {
  char name[64] = {};
  return getlogin_r(name, sizeof(name)) == 0 ? name : "";
}

std::string fromEtc(const char *path) {
  char text[256] = {};
  int file = open(path, O_RDONLY);
  if (file < 0) {
    return "";
  }
  auto got = read(file, text, sizeof(text) - 1);
  close(file);
  return got > 0 ? text : "";
}

// The line `format`, one of <base/username.h>'s, makes of `name`.
std::string line(const char *format, const std::string &name) {
  char text[256] = {};
  snprintf(text, sizeof(text), format, name.c_str(), name.c_str());
  return text;
}

// Whether getpwnam() finds `name` as user ID 1000, with the home directory every program has.
bool named(const std::string &name) {
  const auto *entry = getpwnam(name.c_str());
  return entry && (entry->pw_uid == 1000) && (std::string_view(entry->pw_dir) == "/Home");
}

// Waits up to five seconds for every way a program asks to give `wanted`, as the Time service
// publishes a change to the label.
bool becomes(const std::string &wanted) {
  for (unsigned tries = 0; tries < 100; ++tries) {
    if ((fromPasswd() == wanted) && (fromGroup() == wanted) && (fromLogin() == wanted) &&
        named(wanted) && (fromEtc("/etc/passwd") == line(base::kPasswdLine, wanted)) &&
        (fromEtc("/etc/group") == line(base::kGroupLine, wanted))) {
      return true;
    }
    timespec pause{0, 50'000'000};
    nanosleep(&pause, nullptr);
  }
  base::logError("User name: wanted %s; getpwuid gave %s, getgrgid %s, getlogin_r %s, "
                 "/etc/passwd %s.",
                 wanted.c_str(), fromPasswd().c_str(), fromGroup().c_str(), fromLogin().c_str(),
                 fromEtc("/etc/passwd").c_str());
  return false;
}

// The user name `label` makes.
std::string nameOf(const std::string &label) {
  char name[base::kUserNameSize + 1];
  return base::userNameOf(label, name) ? name : base::kDefaultUserName;
}

// The label of the volume at /User. False if none is there.
bool userLabel(rpc::Vfs::Client &vfs, std::string &label) {
  auto listed = vfs.mountsRequest().send().wait();
  if (!listed.ok()) {
    return false;
  }
  for (auto mount : listed.results().getMounts()) {
    if (std::string_view(mount.getTarget().cStr()) == "/User") {
      label = mount.getLabel().cStr();
      return true;
    }
  }
  return false;
}

bool relabel(rpc::Vfs::Client &vfs, const std::string &label) {
  auto request = vfs.setLabelRequest();
  request.setTarget("/User");
  request.setLabel(label.c_str());
  return request.send().wait().ok();
}

void follows(Checks &checks) {
  auto opened = base::openService("vfs");
  if (!checks.check(opened.ok(), "the namespace could not be opened")) {
    return;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Vfs::kInterfaceId);
  rpc::Vfs::Client vfs(transport);

  std::string original;
  if (!userLabel(vfs, original)) {
    base::logInfo("No volume is at /User, so the user name is not followed.");
    checks.check(becomes(base::kDefaultUserName), "with no user volume the name is not user");
    return;
  }
  checks.check(becomes(nameOf(original)), "the user name is not the one /User's label makes");

  if (checks.check(relabel(vfs, "Suite-User.7"), "/User could not be labeled Suite-User.7")) {
    checks.check(becomes("suite-user.7"), "the user name did not follow /User's label");
  }
  if (checks.check(relabel(vfs, "Not a name"), "/User could not be labeled \"Not a name\"")) {
    checks.check(becomes(base::kDefaultUserName),
                 "a label that is not a user name did not give the default");
  }

  checks.check(relabel(vfs, original), "/User's label could not be put back");
  checks.check(becomes(nameOf(original)), "the user name did not return with /User's label");
}
} // namespace
} // namespace desktop::user_name_test

int useUserName() {
  using namespace desktop::user_name_test;
  Checks checks;
  follows(checks);
  return checks.failures;
}
