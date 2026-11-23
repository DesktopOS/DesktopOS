/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Installed bundles' stamps
 *   Desktop Core Program
 **********************************************************/
#include "stamp.h"
#include <algorithm>
#include <base/channel.h>
#include <base/error.h>
#include <base/log.h>
#include <base/rpc/client.h>
#include <base/vfs.h>
#include <cstdint>
#include <filesystem.rpc.h>
#include <memory>
#include <openssl/evp.h>
#include <string_view>
#include <vector>

namespace desktop::policy {
namespace {

// Bounds on a walk, past which the bundle has no stamp: deeper than any bundle a port makes, and a
// count no application approaches, so a directory chain or a flood of names cannot hold the
// service.
constexpr unsigned kMaximumDepth = 32;
constexpr size_t kMaximumNames = size_t{1} << 18;

// SHA-256 over what the walk adds, each value at a fixed width or after its length, so no two
// different walks add the same bytes.
class Digest {
public:
  Digest() : context_(EVP_MD_CTX_new()) {
    ok_ = context_ && (EVP_DigestInit_ex(context_.get(), EVP_sha256(), nullptr) == 1);
  }

  void add(uint64_t value) {
    uint8_t bytes[8];
    for (size_t index = 0; index < sizeof(bytes); ++index) {
      bytes[index] = static_cast<uint8_t>(value >> (8 * index));
    }
    addBytes(bytes, sizeof(bytes));
  }

  void add(std::string_view text) {
    add(static_cast<uint64_t>(text.size()));
    addBytes(text.data(), text.size());
  }

  // The digest in lowercase hex, or empty if any step failed.
  std::string finish() {
    uint8_t digest[EVP_MAX_MD_SIZE];
    unsigned length = 0;
    if (!ok_ || (EVP_DigestFinal_ex(context_.get(), digest, &length) != 1)) {
      return {};
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string text;
    for (unsigned index = 0; index < length; ++index) {
      text += kHex[digest[index] >> 4];
      text += kHex[digest[index] & 0xf];
    }
    return text;
  }

private:
  void addBytes(const void *bytes, size_t length) {
    ok_ = ok_ && (EVP_DigestUpdate(context_.get(), bytes, length) == 1);
  }

  struct Free {
    void operator()(EVP_MD_CTX *context) const { EVP_MD_CTX_free(context); }
  };
  std::unique_ptr<EVP_MD_CTX, Free> context_;
  bool ok_ = false;
};

struct Named {
  std::string name;
  ::Kind kind = ::Kind::FILE;
  uint16_t mode = 0;
  uint64_t size = 0;
  uint64_t modified = 0;
  uint64_t inode = 0;
};

class Walk {
public:
  // Adds every name in `directory`, which is `within` the bundle, and what is under them.
  bool add(rpc::Directory::Client &directory, const std::string &within, unsigned depth) {
    std::vector<Named> names;
    if (!list(directory, names)) {
      return false;
    }
    std::sort(names.begin(), names.end(),
              [](const Named &one, const Named &other) { return one.name < other.name; });

    for (const auto &named : names) {
      if (++count_ > kMaximumNames) {
        base::logWarning("%s holds more names than a stamp takes.", within.c_str());
        return false;
      }
      auto path = within.empty() ? named.name : within + "/" + named.name;
      digest_.add(static_cast<uint64_t>(named.kind));
      digest_.add(path);
      digest_.add(named.mode);

      switch (named.kind) {
      case ::Kind::FILE:
        addFile(directory, named);
        break;
      case ::Kind::SYMLINK:
        addLink(directory, named);
        break;
      case ::Kind::DIRECTORY:
        if ((depth + 1 >= kMaximumDepth) || !addDirectory(directory, named, path, depth + 1)) {
          return false;
        }
        break;
      default:
        break;
      }
    }
    return true;
  }

  std::string finish() { return digest_.finish(); }

private:
  static bool list(rpc::Directory::Client &directory, std::vector<Named> &into) {
    for (uint32_t cursor = 0;;) {
      auto request = directory.listRequest();
      request.setCursor(cursor);
      auto listed = request.send().wait();
      if (!listed.ok()) {
        return false;
      }
      for (auto entry : listed.results().getEntries()) {
        into.push_back({entry.getName().cStr(), entry.getKind(), entry.getMode(), entry.getSize(),
                        entry.getModified(), entry.getInode()});
      }
      if (!listed.results().getMore()) {
        return true;
      }
      cursor = listed.results().getNext();
    }
  }

  // A file's identity, length and version. A file that cannot be opened adds why instead, so it
  // stamps alike until that changes.
  void addFile(rpc::Directory::Client &directory, const Named &named) {
    digest_.add(named.inode);
    digest_.add(named.size);

    auto request = directory.openRequest();
    request.setName(named.name.c_str());
    auto opened = request.send().wait();
    if (!opened.ok()) {
      digest_.add(uint64_t{2});
      digest_.add(static_cast<uint64_t>(opened.status()));
      return;
    }
    uint64_t version = 0;
    if (!opened.results().getStream() && !opened.results().getSocket()) {
      base::rpc::Client transport(opened.handles.file.take(), rpc::File::kInterfaceId);
      rpc::File::Client file(transport);
      auto asked = file.versionRequest().send().wait();
      if (asked.ok()) {
        version = asked.results().getVersion();
      }
    }

    // Where the file system keeps no version, the time is the best there is, though any program
    // that may write the file may set it back.
    digest_.add(uint64_t{version ? 1u : 0u});
    digest_.add(version ? version : named.modified);
  }

  void addLink(rpc::Directory::Client &directory, const Named &named) {
    auto request = directory.readLinkRequest();
    request.setName(named.name.c_str());
    auto read = request.send().wait();
    if (!read.ok()) {
      digest_.add(uint64_t{2});
      digest_.add(static_cast<uint64_t>(read.status()));
      return;
    }
    digest_.add(uint64_t{1});
    digest_.add(std::string_view(read.results().getTarget().cStr()));
  }

  bool addDirectory(rpc::Directory::Client &directory, const Named &named, const std::string &path,
                    unsigned depth) {
    auto request = directory.openDirectoryRequest();
    request.setName(named.name.c_str());
    auto opened = request.send().wait();
    if (!opened.ok()) {
      digest_.add(uint64_t{2});
      digest_.add(static_cast<uint64_t>(opened.status()));
      return true;
    }
    base::rpc::Client transport(opened.handles.directory.take(), rpc::Directory::kInterfaceId);
    rpc::Directory::Client inner(transport);
    digest_.add(uint64_t{1});
    return add(inner, path, depth);
  }

  Digest digest_;
  size_t count_ = 0;
};
} // namespace

std::string stampOf(const std::string &bundle) {
  base::Channel root;
  uint64_t device = 0;
  if (auto status = vfs::openRoot(root, device); status != SystemCallError::kSuccess) {
    base::logWarning("The namespace could not be opened to stamp %s: %ld.", bundle.c_str(),
                     static_cast<long>(status));
    return {};
  }
  base::rpc::Client rootTransport(std::move(root), rpc::Directory::kInterfaceId);
  rpc::Directory::Client rootDirectory(rootTransport);
  auto opened = vfs::openPath(rootDirectory, bundle, device);
  if (!opened.ok() || !opened.directory.valid()) {
    base::logWarning("%s could not be opened to stamp it: %ld.", bundle.c_str(),
                     static_cast<long>(opened.status));
    return {};
  }
  base::rpc::Client transport(std::move(opened.directory), rpc::Directory::kInterfaceId);
  rpc::Directory::Client directory(transport);
  Walk walk;
  if (!walk.add(directory, {}, 0)) {
    base::logWarning("%s could not be walked to stamp it.", bundle.c_str());
    return {};
  }
  return walk.finish();
}
} // namespace desktop::policy
