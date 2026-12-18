/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Linux's files on the host test
 *   Desktop VM Manager
 **********************************************************/
// places.h on the build machine.
#include "places.h"

#include <cstdio>
#include <vector>

namespace desktop::vms::worker {
namespace {
int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

Places places() {
  Places made([](std::string_view path, bool) {
    return filesystem::view::holds("/User/Home/Work", path) ||
           filesystem::view::holds("/tmp/given", path);
  });
  made.setHostHome("/Volumes/Linux");
  made.setLinuxHome("/home/ada");
  return made;
}

void addresses() {
  check("an address", pathOf("file:///home/ada/a%20b%C3%A9") == "/home/ada/a b\xc3\xa9");
  check("this computer's", pathOf("FILE://localhost/a") == "/a");
  check("one with no host", pathOf("file:/a") == "/a");
  check("another computer's", !pathOf("file://server/a"));
  check("no path", !pathOf("file://") && !pathOf("file:a"));
  check("another scheme", !pathOf("https://example.com/a"));
  check("a path out of its folder", !pathOf("file:///home/ada/../eve"));
  check("a zero byte", !pathOf("file:///a%00b"));
  check("a percent sign alone", pathOf("file:///a%2") == "/a%2");
  check("an address made", addressOf("/a b/\xc3\xa9%") == "file:///a%20b/%C3%A9%25");
}

void paths() {
  auto both = places();
  check("a file at home", both.toHost("/home/ada/a/b") == "/Volumes/Linux/a/b");
  check("home", both.toHost("/home/ada") == "/Volumes/Linux");
  check("another's home", both.toHost("/home/adam/a").empty());
  check("a home in another case", both.toHost("/home/Ada/a").empty());
  check("a shared file", both.toHost("/User/Home/Work/a") == "/User/Home/Work/a");
  check("a shared file through a link", both.toHost("/Home/Work/a") == "/User/Home/Work/a");
  check("a file of Linux's own", both.toHost("/tmp/a").empty());
  check("a file of Linux's own with a host's name", both.toHost("/tmp/given").empty());
  check("a file shared elsewhere", both.toHost("/run/desktop/host/tmp/given") == "/tmp/given");
  check("where the host's files are", both.toHost("/run/desktop/host").empty());
  check("a folder not shared", both.toHost("/User/Home/Other").empty());
  check("a way out of home", both.toHost("/home/ada/../../etc").empty());
  check("no path", both.toHost("").empty() && both.toHost("a").empty());
  check("back home", both.toLinux("/Volumes/Linux/a/b") == "/home/ada/a/b");
  check("back home by another case", both.toLinux("/volumes/linux/a") == "/home/ada/a");
  check("a file of the host's", both.toLinux("/User/Home/a") == "/User/Home/a");
  check("a file of the host's through a link", both.toLinux("/Home/a") == "/User/Home/a");
  check("a file of the host's elsewhere",
        both.toLinux("/tmp/given") == "/run/desktop/host/tmp/given");

  Places unknown([](std::string_view, bool) { return false; });
  check("before either home is known",
        unknown.toHost("/home/ada/a").empty() &&
            unknown.toLinux("/Volumes/Linux/a") == "/Volumes/Linux/a");
}

void lists() {
  auto both = places();
  std::string list = "# copied\r\nfile:///home/ada/a\r\nfile:///User/Home/Work/b%20c\n";
  auto files = both.filesIn(list);
  check("a list of files",
        files && !files->cut &&
            files->paths == std::vector<std::string>{"/Volumes/Linux/a", "/User/Home/Work/b c"});
  check("the list for the host", both.listToHost(list) == "file:///Volumes/Linux/a\r\n"
                                                          "file:///User/Home/Work/b%20c\r\n");
  check("the list back", both.listToLinux(both.listToHost(list)) ==
                             "file:///home/ada/a\r\nfile:///User/Home/Work/b%20c\r\n");
  check("a list with a file the host does not have",
        !both.filesIn("file:///home/ada/a\r\nfile:///tmp/b\r\n"));
  check("a list with a link", !both.filesIn("https://example.com/\r\n"));
  check("an empty list", !both.filesIn("") && both.listToHost("").empty());
  check("what the host copied",
        both.listOf(files) == both.listToLinux(both.listToHost(list)) && both.listOf({}).empty());
  check("a link in a list",
        both.listToLinux("https://example.com/\n") == "https://example.com/\r\n");
}
} // namespace
} // namespace desktop::vms::worker

int main() {
  using namespace desktop::vms::worker;
  addresses();
  paths();
  lists();
  if (failures) {
    return 1;
  }
  std::printf("Linux's files are at the host's paths\n");
  return 0;
}
