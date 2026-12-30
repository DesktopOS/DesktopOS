/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Linux's files on the host
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include "agent.h"
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <filesystem/format.h>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

// The Linux user's home directory as a volume of the host's, which VmManager serves
// through library/filesystem as a format that moves its files' bytes itself and that Linux changes
// (Format::movesBytes, changedElsewhere), and asks the guest's agent for on a files session
// (services/vms/agent.md#files). See services/vms.md#linux-files-on-the-host.
namespace desktop::vms::manager {

// A files session: a channel to the agent's files port, on which requests go out with IDs and
// answers come back in any order. Held by shared_ptr, since the task reading answers holds it until
// the channel ends.
class FilesLink : public std::enable_shared_from_this<FilesLink> {
public:
  FilesLink(base::Executor &executor, base::Channel channel);

  // What a request was answered with: zero or the `errno` value it failed with, or kLost when the
  // session ended first; and the payload of each answer it took, after Answer's own fields.
  struct Answer {
    uint32_t error = 0;
    std::vector<std::string> payloads;

    bool ok() const { return error == 0; }
    const std::string &payload() const {
      static const std::string none;
      return payloads.empty() ? none : payloads.front();
    }
  };
  static constexpr uint32_t kLost = ~uint32_t{0};

  // Starts reading answers.
  void start();

  // Sends `message`, whose first field is a zero for the request's ID, and waits for its answers.
  base::Async<Answer> ask(std::string message);

  // Whether the session has ended, as it does when the guest stops.
  bool lost() const { return lost_; }

  // Ends the session: what is waiting is answered kLost.
  void close();

private:
  struct Waiting {
    explicit Waiting(base::Executor &executor) : answered(executor) {}
    Answer answer;
    bool done = false;
    base::Waiters answered;
  };

  base::Task read(std::shared_ptr<FilesLink> self);
  void received(const std::string &payload);
  void lose();

  base::Executor &executor_;
  base::Channel channel_;
  std::unordered_map<uint32_t, std::shared_ptr<Waiting>> waiting_;
  uint32_t next_ = 0;
  bool lost_ = false;
};

class HomeFormat final : public filesystem::Format {
public:
  // A files session to the guest, which with `start` is started for it if it is not running; none
  // if it could not be had, or without `start`, if the guest is not running.
  using Connect = std::function<base::Async<std::shared_ptr<FilesLink>>(bool start)>;

  // What a guest not running is told to answer for the volume's space: the room on the volume
  // Linux's disk is on.
  using Room = std::function<bool(filesystem::Space &)>;

  HomeFormat(base::Executor &executor, Connect connect, Room room);

  const char *name() const override { return "linux"; }
  base::Async<bool> probe(filesystem::Reader &reader) override;
  const std::string &label() const override { return label_; }
  const std::string &identifier() const override { return identifier_; }
  filesystem::Inode root() const override { return kRoot; }
  uint16_t rootMode() const override { return 0700; }
  bool movesBytes() const override { return true; }
  bool changedElsewhere() const override { return true; }
  bool entriesAsListed() const override { return true; }
  bool links() const override { return true; }
  bool moves() const override { return true; }
  bool replaces() const override { return true; }

  base::Async<SystemCallError> list(filesystem::Reader &reader, filesystem::Inode directory,
                                    std::vector<filesystem::Entry> &into) override;
  base::Async<bool> readLink(filesystem::Reader &reader, filesystem::Inode link,
                             std::string &into) override;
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
  base::Async<SystemCallError> createLink(filesystem::Reader &reader, filesystem::Inode directory,
                                          const std::string &name, const std::string &target,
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
  base::Async<bool> commit(filesystem::Reader &reader) override;
  base::Async<bool> sync(filesystem::Reader &reader, filesystem::Inode file) override;

  // A session to the guest has been opened by something else, as a command's: a directory watched
  // while none was is watched again.
  void guestStarted();

private:
  // The root's inode, which no inode Linux gives is: theirs are 32 bits, or have the top bit set.
  static constexpr filesystem::Inode kRoot = filesystem::Inode{1} << 62;

  // Where a name the format listed or made is: its directory and its name there.
  struct Node {
    filesystem::Inode parent = 0;
    std::string name;
  };

  // A file the agent keeps open for the format, on the session `link` counts.
  struct Handle {
    uint32_t id = 0;
    bool writable = false;
    uint64_t link = 0;
  };

  // The path of a name the format listed or made, relative to the home directory; false for one it
  // does not know.
  bool pathOf(filesystem::Inode inode, std::string &into) const;

  // The inode of the name `name` in `directory`, if the format has seen it.
  std::optional<filesystem::Inode> named(filesystem::Inode directory,
                                         const std::string &name) const;

  // Reads an entry as the agent gives one, without its name.
  static filesystem::Entry entryOf(agent::Reader &reader);

  // Records an entry as `name` in `directory`, and returns it named so.
  filesystem::Entry record(filesystem::Entry entry, filesystem::Inode directory,
                           const std::string &name);

  // The session, opened if there is none: with `start`, starting the guest if it is not running,
  // and otherwise only if it is.
  base::Async<std::shared_ptr<FilesLink>> link(bool start = true);

  // Asks the agent, on a new session if the one asked on ended first.
  base::Async<FilesLink::Answer> ask(const std::string &message);

  // A handle to a file, opened if none is kept on the current session, for writing if `writing`.
  base::Async<std::optional<Handle>> handle(filesystem::Inode file, bool writing);

  // Keeps a handle the agent gave, closing the least recently used beyond kHandles.
  base::Async<bool> keep(filesystem::Inode file, Handle handle);

  // Closes the handle kept for a file, if one is, and one the agent gave the format and it has no
  // use for.
  base::Async<bool> drop(filesystem::Inode file);
  base::Async<bool> closeHandle(uint32_t id, uint64_t link);

  // Changes a file by path, or through its handle for an orphan; see agent.md#files.
  base::Async<SystemCallError> change(const filesystem::Place &target, uint32_t what,
                                      uint64_t length, uint64_t modified, uint16_t mode,
                                      filesystem::Entry &into);

  // Makes a name: a file, a directory or a link.
  base::Async<SystemCallError> make(filesystem::Inode directory, const std::string &name,
                                    uint32_t type, uint16_t mode, const std::string &target,
                                    filesystem::Entry &into);

  // Forgets a name that is gone.
  void forget(filesystem::Inode inode);

  Connect connect_;
  Room room_;
  std::string label_ = "Linux";
  std::string identifier_ = "linux:home";

  std::shared_ptr<FilesLink> link_;
  // Counts the sessions the format has had, which a handle names the one of.
  uint64_t links_ = 0;
  base::AsyncMutex linking_;

  // The root has been listed once, as the volume is mounted.
  bool mounted_ = false;

  std::unordered_map<filesystem::Inode, Node> nodes_;
  std::unordered_map<filesystem::Inode, filesystem::Entry> entries_;

  // Kept open, most recently used first, at most kHandles of them.
  std::list<std::pair<filesystem::Inode, Handle>> handles_;
  base::AsyncMutex opening_;

  // Files removed or replaced while something here still has them, which only their handles reach.
  std::unordered_map<filesystem::Inode, Handle> orphans_;

  // This session's handles written through since Linux last synced them.
  std::set<uint32_t> written_;

  // Counts the guest's starts the format has heard of, which wake awaitChange() while no session is
  // open; and directories stopAwaiting() ended the wait on.
  uint64_t starts_ = 0;
  base::Waiters started_;
  std::set<filesystem::Inode> stopped_;
};
} // namespace desktop::vms::manager
