/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A share as a file system format
 *   Desktop SMB File System
 **********************************************************/
#pragma once
#include <base/clock.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <deque>
#include <filesystem/format.h>
#include <filesystem/name.h>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <smb/client.h>
#include <string>
#include <unordered_map>

// One connected share, served through library/filesystem as a format that moves its files' bytes
// itself and that other machines change (Format::movesBytes, changedElsewhere). SMB opens files
// by path, and the library names them by inode, so this keeps where each name it listed or made
// is. See services/smb.md.
namespace desktop::smbfs {

class ShareFormat final : public filesystem::Format {
public:
  // What a request found when its share's connection, session or tree was lost: the session its
  // tree was on, the request, and what it answered.
  struct Lost {
    std::shared_ptr<smb::Session> session;
    const char *doing = "";
    smb::Status status = 0;
  };

  // Connects the share afresh when what it was reached through is lost: SmbFs's, which knows the
  // share's address and login and shares one session to a server among its shares, so it connects
  // the session again only if no other share has done so already.
  using Reconnect =
      std::function<base::Async<smb::Status>(const Lost &, std::shared_ptr<smb::Tree> &)>;

  ShareFormat(base::Executor &executor, std::shared_ptr<smb::Tree> tree, Reconnect reconnect,
              std::string label, std::string identifier);
  ~ShareFormat() override;

  const char *name() const override { return "smb"; }
  base::Async<bool> probe(filesystem::Reader &reader) override;
  const std::string &label() const override { return label_; }
  const std::string &identifier() const override { return identifier_; }
  bool readOnly() const override { return readOnly_; }
  filesystem::Inode root() const override { return root_; }
  bool movesBytes() const override { return true; }
  bool changedElsewhere() const override { return true; }
  bool entriesAsListed() const override { return true; }
  bool moves() const override { return true; }
  bool replaces() const override { return true; }

  base::Async<SystemCallError> list(filesystem::Reader &reader, filesystem::Inode directory,
                                    std::vector<filesystem::Entry> &into) override;
  base::Async<filesystem::Extent> extent(filesystem::Reader &reader, filesystem::Inode file,
                                         uint64_t offset) override;
  base::Async<bool> fetch(filesystem::Reader &reader, filesystem::Inode file, uint64_t offset,
                          uint64_t length, uint8_t *into) override;
  base::Async<bool> store(filesystem::Reader &reader, filesystem::Inode file, uint64_t offset,
                          const uint8_t *bytes, uint64_t length) override;
  base::Async<bool> space(filesystem::Reader &reader, filesystem::Space &into) override;

  base::Async<bool> allocate(filesystem::Reader &reader, const filesystem::Place &file,
                             uint64_t offset, uint64_t length, uint64_t modified,
                             filesystem::Entry &into) override;
  base::Async<SystemCallError> truncate(filesystem::Reader &reader, const filesystem::Place &file,
                                        uint64_t size, uint64_t modified,
                                        filesystem::Entry &into) override;
  base::Async<SystemCallError> setModified(filesystem::Reader &reader,
                                           const filesystem::Place &target, uint64_t modified,
                                           filesystem::Entry &into) override;
  base::Async<SystemCallError> setMode(filesystem::Reader &reader, const filesystem::Place &target,
                                       uint16_t mode, filesystem::Entry &into) override;
  base::Async<SystemCallError> create(filesystem::Reader &reader, filesystem::Inode directory,
                                      const std::string &name, bool isDirectory, uint16_t mode,
                                      uint64_t modified, filesystem::Entry &into) override;
  base::Async<SystemCallError> remove(filesystem::Reader &reader, filesystem::Inode directory,
                                      const std::string &name) override;
  base::Async<SystemCallError> orphan(filesystem::Reader &reader, filesystem::Inode directory,
                                      const std::string &name, filesystem::Inode &into) override;
  base::Async<bool> release(filesystem::Reader &reader, filesystem::Inode orphan) override;
  base::Async<SystemCallError> rename(filesystem::Reader &reader, filesystem::Inode directory,
                                      const std::string &name, filesystem::Inode into,
                                      const std::string &to, bool replace,
                                      filesystem::Entry &renamed,
                                      filesystem::Inode &displaced) override;
  base::Async<bool> awaitChange(filesystem::Reader &reader, filesystem::Inode directory) override;
  base::Async<bool> stopAwaiting(filesystem::Reader &reader, filesystem::Inode directory) override;
  base::Async<std::optional<Break>> awaitBreak(filesystem::Reader &reader) override;
  base::Async<bool> answer(filesystem::Reader &reader, const Break &done) override;
  bool listingHeld(filesystem::Inode directory) const override;
  uint64_t readAhead(filesystem::Inode file) const override;
  bool gone(filesystem::Inode file) const override { return !nodes_.count(file); }

  // Each waits for the server to answer, so one at a time would leave the link idle in between.
  unsigned storesAtOnce() const override { return 8; }

  // Copied by the server, between files of this share or of another connected through the same
  // session, whose format `source` then is.
  bool copiesRanges() const override { return true; }
  base::Async<SystemCallError> copyRange(filesystem::Reader &reader, filesystem::Format &source,
                                         const filesystem::Place &from, uint64_t fromOffset,
                                         const filesystem::Place &into, uint64_t offset,
                                         uint64_t length, uint64_t modified, uint64_t &copied,
                                         filesystem::Entry &updated) override;
  base::Async<bool> commit(filesystem::Reader &reader) override;
  base::Async<bool> sync(filesystem::Reader &reader, filesystem::Inode file) override;

  // Closes every handle kept open, before the share is disconnected, after which no break is
  // reported.
  base::Async<bool> closeAll();

  // Whether a lease key is one of this share's, so that a break of it that arrives on the session
  // its shares share is this share's to do.
  bool leases(const smb::LeaseKey &key) const { return leased_.count(key) != 0; }

  // A lease break that arrived on a connection, which is ignored unless this share's tree is on
  // it. A key the share does not know is answered as it is.
  void leaseBroken(const smb::Connection *from, const smb::LeaseBreak &broken);

  const std::shared_ptr<smb::Tree> &tree() const { return tree_; }

  // Whether a name is one this format hides: a removed file's while something still has it.
  static bool hidden(const std::string &name);

private:
  // Where a name the format listed or made is: its directory and its name there.
  struct Node {
    filesystem::Inode parent = 0;
    std::string name;
  };

  // Orders names by directory and then as names are compared, so a directory's are together.
  struct NameOrder {
    bool operator()(const Node &left, const Node &right) const {
      return (left.parent != right.parent) ? (left.parent < right.parent)
                                           : (filesystem::compareNames(left.name, right.name) < 0);
    }
  };

  // What a name was last seen to be, and the listing that last showed it.
  struct Named {
    filesystem::Inode inode = 0;
    uint64_t listing = 0;
  };

  // A file kept open, with what its CREATE said of it, so a listing that says otherwise can tell
  // the file changed and the handle may read another's bytes. `writable` if it was opened for
  // writing, and `written` while what was written through it is not yet flushed.
  struct Handle {
    smb::FileId id;
    uint64_t size = 0;
    uint64_t written = 0;
    bool writable = false;
    bool flushed = true;
  };

  // What the format will tell the server of a file at the next commit or sync, rather than at each
  // write: a length it grew to, and a time it was given.
  struct Owed {
    std::optional<uint64_t> length;
    std::optional<uint64_t> modified;
    bool operator==(const Owed &) const = default;
  };

  // The path of a name the format listed or made, relative to the share; false for one it does
  // not know.
  bool pathOf(filesystem::Inode inode, std::string &into) const;

  // The inode a name is known by: the server's identifier, or one made up for the mount's life
  // where the server has none.
  filesystem::Inode identify(uint64_t fileId, filesystem::Inode parent, const std::string &name);

  // Records that a name is an inode, and so where the inode is. What had the name before, as where
  // another machine saves a file by replacing it, is retired. unname() records that a name is gone.
  void nameIs(filesystem::Inode inode, filesystem::Inode parent, const std::string &name);
  void unname(filesystem::Inode parent, const std::string &name);

  // Forgets the inodes whose names went elsewhere (retired_), and what was below those that were
  // directories, but for what the format still has open, which a later listing sees to. What it
  // owed the server for one goes with it: the name it would be told by may be another file's now.
  void forgetRetired();

  // The inode of the name `name` in `directory`, if the format has seen it.
  std::optional<filesystem::Inode> named(filesystem::Inode directory,
                                         const std::string &name) const;

  // The entry the format last knew for a file, with what it owes the server applied.
  filesystem::Entry known(filesystem::Inode inode) const;

  // A handle to a file, opened by path if none is kept, for writing if `writing`; none if it
  // cannot be opened, with what the server answered in `status`.
  base::Async<std::optional<Handle>> handle(filesystem::Inode file, bool writing,
                                            smb::Status &status, bool retried = false);

  // Closes the handle kept for a file, if one is.
  base::Async<bool> drop(filesystem::Inode file);

  // Opens a name to change it and closes it again: `change` is given its handle. `lease` is what
  // leaseFor() asks for the name, so the change breaks none of this format's own leases.
  template <typename Change>
  base::Async<smb::Status> changing(const std::string &path, uint32_t access, uint32_t options,
                                    std::optional<smb::LeaseRequest> lease, Change change);

  // A lease on what an inode names, asked for with each open of it, and on the directory it is in
  // as its parent; none where the server grants no lease on such a thing.
  std::optional<smb::LeaseRequest> leaseFor(filesystem::Inode inode, bool directory);

  // Records what an open of an inode was granted of its lease.
  void granted(filesystem::Inode inode, const smb::Opened &opened);

  // A lease key no inode has; false if no random bytes could be had, when no lease is asked for.
  bool freshKey(smb::LeaseKey &into);

  // Gives an inode a new lease key, as when the server refuses the one it had
  // (STATUS_INVALID_PARAMETER: a key names one file, and a made-up inode may come to name another).
  bool rekey(filesystem::Inode inode);

  // Forgets a name that is gone: where it was, what it was, what it owed and its lease.
  void forget(filesystem::Inode inode);

  // Records that the format changed an inode, once the server has: made, renamed or removed it, or
  // set its length, time or mode. A listing under way meanwhile may show the server as it was
  // before, so list() keeps what the format did over what it shows.
  void recordChange(filesystem::Inode inode);

  // Opens with `open`, asking for the inode's lease, and again with a new key if the server
  // refuses that one.
  base::Async<smb::Status> opening(std::shared_ptr<smb::Tree> tree, smb::Open &open,
                                   filesystem::Inode inode, bool directory, smb::Opened &into);

  // Keeps a directory's handle open so its lease on the listing lasts, closing the least recently
  // listed beyond kListings; closes the one a directory had kept.
  base::Async<bool> keepListing(filesystem::Inode directory, smb::FileId id);
  base::Async<bool> closeListing(filesystem::Inode directory);

  // Closes the handle awaitChange() keeps for a directory, which ends what waits on it.
  base::Async<bool> closeWatched(filesystem::Inode directory);

  // Deletes what a path names, clearing the read-only attribute first where that is what has the
  // server refuse: removing a file depends on its directory, not on the file
  // (services/files.md#permissions).
  base::Async<smb::Status> deleting(const std::string &path, bool directory,
                                    std::optional<smb::LeaseRequest> lease);

  // Clears a directory the server says is not empty of the files removed from it that listings
  // hide: one something here still has moves to the directory above, and one left behind when a
  // machine lost its connection, or stopped, is deleted. False if there were none, or if the
  // directory holds anything else.
  base::Async<bool> clearRemoved(filesystem::Inode directory, const std::string &path);

  // Closes whatever the format keeps open below a directory, files, listings and watches, since a
  // server may refuse to rename a directory below which the connection has something open, as
  // Samba does.
  base::Async<bool> closeBelow(filesystem::Inode directory);

  // Tells the server what is owed for a file, and has it flush what was written.
  base::Async<bool> settle(filesystem::Inode file);

  // Whether a request failed because the connection, the session or the share's connection on it
  // is gone, which connecting afresh may mend.
  static bool lost(smb::Status status);

  // Connects the share afresh, unless that was done since `seen`, the generation the failed request
  // was made in; true once a fresh tree serves the share. `doing` and `status` are the request that
  // failed and what it answered, for the log and for Reconnect. Tries for a while, waiting longer
  // between tries; a server that answers none of them is not tried again for a few seconds, so that
  // each request meanwhile fails at once rather than waiting through the tries again.
  base::Async<bool> relink(uint64_t seen, const char *doing, smb::Status status);

  base::Executor &executor_;
  std::shared_ptr<smb::Tree> tree_;
  Reconnect reconnect_;

  // Counts the connections the share has been reached through, so a request that failed on one
  // already replaced does not replace it again.
  uint64_t generation_ = 0;
  base::AsyncMutex relinking_;
  std::optional<base::Deadline> unreachableUntil_;
  std::string label_;
  std::string identifier_;
  bool readOnly_ = true;
  filesystem::Inode root_ = 1;

  // Where each inode is, and what each name is: a file with several names on the server is where
  // it was last listed.
  std::unordered_map<filesystem::Inode, Node> nodes_;
  std::map<Node, Named, NameOrder> names_;
  uint64_t listed_ = 0;
  std::set<filesystem::Inode> retired_;

  // Counts the format's changes to inodes (recordChange()), and, while any listing is under way,
  // the count at each inode's latest, which a listing compares with the count when it began.
  uint64_t changes_ = 0;
  std::unordered_map<filesystem::Inode, uint64_t> changedAt_;
  unsigned listingsUnderway_ = 0;
  std::unordered_map<filesystem::Inode, filesystem::Entry> entries_;
  std::unordered_map<std::string, filesystem::Inode> madeUp_;
  filesystem::Inode nextMadeUp_ = filesystem::Inode{1} << 62;
  std::unordered_map<filesystem::Inode, Owed> owed_;

  // Removed files something still has: the hidden name each was given, which release() deletes, or
  // empty for one a rename replaced, which the server deleted already.
  std::unordered_map<filesystem::Inode, std::string> removed_;
  uint64_t removals_ = 0;

  // Hidden names that could not be deleted because the server could not be reached, which commit()
  // tries again.
  std::vector<std::string> undeleted_;

  // A directory awaitChange() waits on, kept open so the server holds what changes between waits,
  // with the connection's generation it was opened in.
  struct Watched {
    smb::FileId id;
    uint64_t generation = 0;
  };
  std::unordered_map<filesystem::Inode, Watched> watched_;

  // Kept open, most recently used first, at most kHandles of them; opening one is a round trip, and
  // a file is read and written in many fills and writebacks.
  std::list<std::pair<filesystem::Inode, Handle>> handles_;
  base::AsyncMutex opening_;

  // A lease's key, made when first asked for and kept for the mount's life, and what the server
  // last said the lease is: `breaking` while a break, the latest of which is `breakingToken`, is
  // being done, which no open meanwhile undoes.
  struct Lease {
    smb::LeaseKey key{};
    uint32_t state = 0;
    std::optional<uint32_t> breaking;
    uint64_t breakingToken = 0;
  };
  std::unordered_map<filesystem::Inode, Lease> leases_;
  std::map<smb::LeaseKey, filesystem::Inode> leased_;

  // Directories whose handles are kept open for the lease on their listing, most recently listed
  // first.
  std::list<std::pair<filesystem::Inode, smb::FileId>> listings_;

  // Breaks not yet taken by awaitBreak(), and those taken and not yet answered, by token, with the
  // connection's generation they came on.
  struct Breaking {
    smb::LeaseBreak broken;
    uint64_t generation = 0;
  };
  std::deque<Break> untaken_;
  std::unordered_map<uint64_t, Breaking> breaks_;
  uint64_t nextBreak_ = 1;
  base::Waiters breaking_;
  bool closed_ = false;
};
} // namespace desktop::smbfs
