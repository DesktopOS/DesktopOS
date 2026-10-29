/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Open service's helper
 *   Desktop Open Service
 **********************************************************/
#include "sniffer.h"

#include <applications/types.h>
#include <base/channel.h>
#include <base/process.h>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <cstdio>
#include <exception>
#include <fcntl.h>
#include <open.capnp.h>
#include <regex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

// Reads the first bytes of the files the Open service asks about and answers with their types, and
// matches text a person plumbs against the plumbing rules' patterns, so that the service never
// parses what a file holds or runs a pattern over what a caller sent. The service starts it
// restricted to the files themselves, or to nothing for text, with no other service, and ends it if
// it does not answer. See services/open.md#the-sniffer.
namespace desktop::open {
namespace {

// A file's type, or empty for one that is not there or cannot be read.
std::string typeOf(const applications::Types &types, const std::string &path) {
  struct stat information{};
  if (::stat(path.c_str(), &information) != 0) {
    return {};
  }
  if (S_ISDIR(information.st_mode)) {
    return types.identify({}, path, true);
  }
  // A device or anything else that is not a plain file is not read, since reading one could wait
  // forever or change it.
  if (!S_ISREG(information.st_mode)) {
    return std::string(applications::kDataType);
  }

  const int descriptor = ::open(path.c_str(), O_RDONLY);
  if (descriptor < 0) {
    return {};
  }
  std::vector<unsigned char> head(applications::Type::kHead);
  size_t filled = 0;
  while (filled < head.size()) {
    auto count = ::read(descriptor, head.data() + filled, head.size() - filled);
    if (count <= 0) {
      break;
    }
    filled += static_cast<size_t>(count);
  }
  ::close(descriptor);
  return types.identify({head.data(), filled}, path);
}

// The first of `patterns` that matches all of `text`, and its groups, or -1. A pattern that does
// not compile, or that takes too long to match, matches nothing.
int match(const std::string &text, const capnp::List<capnp::Text>::Reader &patterns,
          std::vector<std::string> &captures) {
  for (unsigned index = 0; index < patterns.size(); ++index) {
    try {
      std::regex pattern(patterns[index].cStr(), std::regex::ECMAScript);
      std::smatch found;
      if (std::regex_match(text, found, pattern)) {
        for (const auto &group : found) {
          captures.push_back(group.matched ? group.str() : std::string());
        }
        return static_cast<int>(index);
      }
    } catch (const std::regex_error &) {
    }
  }
  return -1;
}

int run() {
  base::Channel channel(
      ChannelHandle(static_cast<uint64_t>(base::takeStartupHandle(kExaminationStartupHandle))));
  if (!channel.valid()) {
    std::fprintf(stderr, "Sniffer is started by the Open service.\n");
    return 2;
  }

  std::vector<capnp::word> words(65536 / sizeof(capnp::word));
  auto size = words.size() * sizeof(capnp::word);
  size_t handles = 0;
  if (!channel.tryRead(words.data(), &size, nullptr, &handles)) {
    return 1;
  }
  capnp::FlatArrayMessageReader reader(kj::arrayPtr(words.data(), size / sizeof(capnp::word)));
  auto examination = reader.getRoot<::Examination>();

  applications::Types types;
  std::string error;
  if (!types.parse(examination.getRegistry().cStr(), error)) {
    return 1;
  }

  capnp::MallocMessageBuilder builder;
  auto findings = builder.initRoot<::Findings>();
  auto files = examination.getFiles();
  auto found = findings.initTypes(files.size());
  for (unsigned index = 0; index < files.size(); ++index) {
    found.set(index, typeOf(types, files[index].cStr()).c_str());
  }
  if (examination.hasText()) {
    std::vector<std::string> captures;
    findings.setRule(match(examination.getText().cStr(), examination.getPatterns(), captures));
    auto list = findings.initCaptures(static_cast<unsigned>(captures.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      list.set(index, captures[index].c_str());
    }
  }
  auto flat = capnp::messageToFlatArray(builder);
  channel.write(flat.begin(), flat.size() * sizeof(capnp::word));
  return 0;
}
} // namespace
} // namespace desktop::open

int main(int, char *[], char *[]) {
  try {
    return desktop::open::run();
  } catch (const std::exception &) {
    return 1;
  }
}
