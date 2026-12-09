/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/log.h>
#include <cerrno>
#include <ctime>
#include <fcntl.h>
#include <settings/registry.h>
#include <string>
#include <sys/utsname.h>
#include <unistd.h>

// The system's host name: the network settings' as gethostname(), uname() and /etc/hostname give
// it, followed as it changes, and the names the settings refuse. Not that DHCP servers are told it,
// which QEMU's server does not show. See services/network.md#the-host-name.
namespace desktop::host_name_test {
namespace {
struct Checks {
  int failures = 0;

  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Host name check failed: %s (errno %d).", message, errno);
      ++failures;
    }
    return okay;
  }
};

std::string fromGethostname() {
  char name[256] = {};
  return gethostname(name, sizeof(name)) == 0 ? name : "";
}

std::string fromUname() {
  struct utsname system = {};
  return uname(&system) == 0 ? system.nodename : "";
}

std::string fromEtc() {
  char text[128] = {};
  int file = open("/etc/hostname", O_RDONLY);
  if (file < 0) {
    return "";
  }
  auto got = read(file, text, sizeof(text) - 1);
  close(file);
  return got > 0 ? text : "";
}

// Waits up to five seconds for every way a program asks to give `wanted`, as the Time service
// publishes a change to the setting.
bool becomes(const std::string &wanted) {
  for (unsigned tries = 0; tries < 100; ++tries) {
    if (fromGethostname() == wanted && fromUname() == wanted && fromEtc() == wanted + "\n") {
      return true;
    }
    timespec pause{0, 50'000'000};
    nanosleep(&pause, nullptr);
  }
  base::logError("Host name: wanted %s; gethostname gave %s, uname %s, /etc/hostname %s.",
                 wanted.c_str(), fromGethostname().c_str(), fromUname().c_str(), fromEtc().c_str());
  return false;
}

void follows(Checks &checks) {
  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.network", error);
  if (!checks.check(store != nullptr, "the network settings could not be opened")) {
    return;
  }

  // A run that failed partway may have left a name set.
  checks.check(store->reset("hostname", error) && store->save(error),
               "the host name could not be reset");
  checks.check(becomes("desktop"), "the default host name is not desktop");

  checks.check(store->set("hostname", settings::Value("Suite-Host-7"), error) && store->save(error),
               "the host name could not be set");
  checks.check(becomes("Suite-Host-7"), "the host name did not follow the setting");

  char small[8] = {};
  errno = 0;
  checks.check(gethostname(small, sizeof(small)) < 0 && errno == ENAMETOOLONG,
               "gethostname into too small a buffer did not fail with ENAMETOOLONG");

  for (const auto &refused :
       {std::string(), std::string("-host"), std::string("host-"), std::string("two words"),
        std::string("host.example"), std::string(64, 'a')}) {
    settings::Diagnostic expected;
    checks.check(!store->set("hostname", settings::Value(refused), expected),
                 "the network settings took a name that is not a host name");
  }
  const auto *kept = store->get("hostname");
  checks.check(kept && kept->isString() && kept->asString() == "Suite-Host-7",
               "a refused name changed the setting");

  checks.check(store->reset("hostname", error) && store->save(error),
               "the host name could not be reset");
  checks.check(becomes("desktop"), "the reset host name is not desktop");
}
} // namespace
} // namespace desktop::host_name_test

int useHostName() {
  using namespace desktop::host_name_test;
  Checks checks;
  follows(checks);
  return checks.failures;
}
