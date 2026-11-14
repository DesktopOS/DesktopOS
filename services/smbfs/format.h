/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A share as a file system format
 *   Desktop SMB File System
 **********************************************************/
#pragma once
#include <base/executor.h>
#include <filesystem/format.h>
#include <list>
#include <memory>
#include <optional>
#include <smb/client.h>
#include <string>
#include <unordered_map>

// One connected share, read through library/filesystem as a format that moves its files' bytes
// itself and that other machines change (Format::movesBytes, changedElsewhere). SMB opens files
// by path, and the library names them by inode, so this keeps where each name it listed is. See
// services/smb.md.
namespace desktop::smbfs {

class ShareFormat final : public filesystem::Format {
public:
  ShareFormat(base::Executor &executor, std::shared_ptr<smb::Tree> tree, std::string label,
              std::string identifier);
  ~ShareFormat() override;

  const char *name() const override { return "smb"; }
  base::Async<bool> probe(filesystem::Reader &reader) override;
  const std::string &label() const override { return label_; }
  const std::string &identifier() const override { return identifier_; }
  bool readOnly() const override { return true; }
  filesystem::Inode root() const override { return root_; }
  bool movesBytes() const override { return true; }
  bool changedElsewhere() const override { return true; }

  base::Async<bool> list(filesystem::Reader &reader, filesystem::Inode directory,
                         std::vector<filesystem::Entry> &into) override;
  base::Async<filesystem::Extent> extent(filesystem::Reader &reader, filesystem::Inode file,
                                         uint64_t offset, filesystem::ExtentUse use) override;
  base::Async<bool> fetch(filesystem::Reader &reader, filesystem::Inode file, uint64_t offset,
                          uint64_t length, uint8_t *into) override;
  base::Async<bool> space(filesystem::Reader &reader, filesystem::Space &into) override;

  // Closes every handle kept open, before the share is disconnected.
  base::Async<bool> closeAll();

  const std::shared_ptr<smb::Tree> &tree() const { return tree_; }

private:
  // Where a name the format listed is: its directory and its name there.
  struct Node {
    filesystem::Inode parent = 0;
    std::string name;
  };

  // A file kept open for reading, with what its CREATE said of it, so a listing that says
  // otherwise can tell the file changed and the handle may read another's bytes.
  struct Handle {
    smb::FileId id;
    uint64_t size = 0;
    uint64_t written = 0;
  };

  // The path of a name the format listed, relative to the share; false for one it does not know.
  bool pathOf(filesystem::Inode inode, std::string &into) const;

  // The inode a listed name is known by: the server's identifier, or one made up for the mount's
  // life where the server has none.
  filesystem::Inode inodeOf(uint64_t fileId, filesystem::Inode parent, const std::string &name);

  // A handle to read a file through, opened by path if none is kept; none if it cannot be opened.
  base::Async<std::optional<Handle>> handle(filesystem::Inode file);

  // Closes the handle kept for a file, if one is.
  base::Async<bool> drop(filesystem::Inode file);

  std::shared_ptr<smb::Tree> tree_;
  std::string label_;
  std::string identifier_;
  filesystem::Inode root_ = 1;

  std::unordered_map<filesystem::Inode, Node> nodes_;
  std::unordered_map<std::string, filesystem::Inode> madeUp_;
  filesystem::Inode nextMadeUp_ = filesystem::Inode{1} << 62;

  // Kept open for reading, most recently used first, at most kHandles of them; opening one is a
  // round trip, and a file is read in many fills.
  std::list<std::pair<filesystem::Inode, Handle>> handles_;
  base::AsyncMutex opening_;
};
} // namespace desktop::smbfs
