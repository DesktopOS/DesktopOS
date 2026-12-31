/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A mounted volume and everything served out of it
 *   Desktop File System Library
 **********************************************************/
#include <algorithm>
#include <base/channel.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/rpc/server.h>
#include <base/system/system.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <base/trace.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <bit>
#include <chrono>
#include <coroutine>
#include <deque>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/changes.h>
#include <filesystem/entry.h>
#include <filesystem/lockservice.h>
#include <filesystem/name.h>
#include <filesystem/state.h>
#include <filesystem/volume.h>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string.h>
#include <text/utf8.h>
#include <unordered_map>
#include <utility>

#include "unwritten.h"

namespace desktop::filesystem {
namespace {

constexpr size_t kPageSize = 0x1000;

// How often a volume writes back dirty data. The kernel never pushes dirty pages out (it just skips
// them when reclaiming), so this is both when data reaches the disk unprompted and when its memory
// becomes reclaimable again. See services/files.md.
constexpr uint64_t kFlushInterval = 5000000;

// The most a write() may store before asking for more of the range File.allocate prepared for it,
// and the most written back before a file's writers are let at it again, but for a format that has
// more on its way at once (Format::storesAtOnce). A write of any size then holds only this much
// more than the volume's limit, and one waits for no more than this to be written.
constexpr uint64_t kAtOnce = 1024 * 1024;

// How long writers go by what the kernel last said of memory.
constexpr auto kLimitsLast = std::chrono::milliseconds(10);

// A file holding less than this unwritten is not slowed on the way to the volume's limit, only
// stopped at it, so a program saving something small does not wait behind one copying a film.
constexpr uint64_t kLittle = 1024 * 1024;

// How long a directory's listing serves a volume changed elsewhere (Format::changedElsewhere)
// before it is listed again: as Linux's SMB client keeps attributes by default, and as it keeps a
// directory's entries under a lease (Format::listingHeld). A server's lease covers what changes
// through the server, and a held listing still expires for what changes on the server's own disk,
// which Samba, for one, does not see.
constexpr auto kListingLifetime = std::chrono::seconds(1);
constexpr auto kHeldListingLifetime = std::chrono::seconds(30);

// Reading ahead (Format::readAhead): the size of the chunks a file is read ahead in, each one
// fetch(), so one round trip to a share's server, or for a device four of the volume's claimed
// buffers, read one after another; the window a reader starts with, which doubles
// with each chunk it reaches, up to what the format allows; and how many readers of one file are
// followed at once, as a film's pictures and sound are read from two places in it.
constexpr uint64_t kAheadChunk = 1024 * 1024;
constexpr uint64_t kFirstWindow = 2 * kAheadChunk;
constexpr size_t kStreams = 4;

// The most a volume holds read ahead of all its files' readers at once, so that many readers of
// many files cost the volume's process a bounded amount of memory; a reader past it is filled the
// ordinary way beyond what it was read ahead.
constexpr uint64_t kAheadMemory = 32 * 1024 * 1024;

// How many pieces a File.prefetch reads at once: one per buffer of the reader's background pool,
// which is its own, so the fills faults make keep all of theirs. A piece is a buffer's worth,
// 1 MB.
constexpr size_t kPrefetchWorkers = 4;

uint64_t roundUp(uint64_t value, uint64_t to) { return (value + to - 1) / to * to; }

uint64_t roundDown(uint64_t value, uint64_t to) { return value / to * to; }
} // namespace

class DirectoryService;
class FileService;

// Per-volume state, out of line so the header costs includers nothing.
struct Volume::State {
  base::Executor &executor;
  std::unique_ptr<Format> format;
  std::unique_ptr<Reader> reader;

  // Where Volume::verify has got to, and who is waiting for it to finish.
  enum class Verified { kNotYet, kRunning, kPassed, kFailed };
  Verified verified = Verified::kNotYet;
  std::vector<base::Channel> verifyWaiters;

  // The pager's port, bound to the executor's, so requests arrive as work on the loop rather than a
  // separate thread.
  base::Port port;
  base::Pager pager;
  base::Timer flushTimer;
  bool active = true;

  // Part of a file read ahead into memory of the volume's own before any fault asked for it
  // (Format::readAhead): where it is in the file, and once fetched whether that worked. The fault
  // that reaches it waits for it, if it is still being read, and gives the kernel all of it.
  struct Chunk {
    uint64_t offset = 0;
    uint64_t length = 0;
    base::Pageset pages;
    base::Vmar reservation;
    uint8_t *at = nullptr;
    bool done = false;
    bool ok = false;
    std::vector<std::coroutine_handle<>> waiting;

    // What the volume's chunks hold in all, which this counts in while it lasts.
    std::shared_ptr<uint64_t> held;
    ~Chunk() {
      if (held) {
        *held -= length;
      }
    }
  };

  // What every chunk read ahead of the volume's files holds, at most kAheadMemory. Shared with the
  // chunks, which a fetch can keep past the volume.
  std::shared_ptr<uint64_t> aheadHeld = std::make_shared<uint64_t>(0);

  // One reader going through a file in order, as its faults show: where its next fault is
  // expected, and once two came in order, how far past that the file is read ahead for it, how far
  // that has got, and the chunks read that it has not reached, in order.
  struct Stream {
    uint64_t next = 0;
    uint64_t window = 0;
    uint64_t fetched = 0;
    uint64_t used = 0;
    std::deque<std::shared_ptr<Chunk>> chunks;
  };

  // One open file: its inode, length, and the pageset caching it. Opening a name twice returns the
  // same pageset; that is the whole caching model.
  //
  // Stored by pointer and never moved, since the pager key is the index and fills hold a reference
  // across disk reads.
  struct File {
    File(base::Executor &executor, uint64_t &unwritten)
        : granted(unwritten), passing(executor), writeLock(executor) {}

    // Its place in State::files, which is also its pageset's pager key.
    size_t index = 0;

    // File channels serving it whose caller has not closed its end, which fileChannelEnded counts
    // down rather than looking through every channel the volume serves.
    size_t channels = 0;
    Inode inode = 0;
    uint64_t size = 0;
    base::Pageset pages;

    // Bytes of the volume it takes (Entry::allocated), as its entry last said.
    uint64_t allocated = 0;

    // The modification time from the directory entry it was opened from. Kept because a file has no
    // record of its own; the entry holds it.
    uint64_t modified = 0;

    // When the volume last dated a write to the file, in now()'s seconds, so further writes within
    // that second ask the format nothing (see date()). Zero once Directory.setModified sets a time,
    // so the next write dates the file again.
    uint64_t datedAt = 0;

    // Whether the stores since the last writeback are dated. A write, a write fault or a length
    // change dates them; a store to a page granted before the last writeback asks nothing, and
    // the writeback collecting it dates the file instead. Directory.setModified writes the file
    // back before setting a time and clears this, so only stores after it move the time.
    //
    // While a pass over the file goes on (writeBack), which lets writers in between its pieces,
    // this is of the stores since it began, and `datedBefore` of those it has still to collect.
    bool dated = false;
    bool datedBefore = false;

    // The length, modification time and allocated size, published to the file's descriptions while
    // one has the file open. Every change to one publishes: see record() and reading a directory.
    // What is published of the length is what `shown` shows of it, which writes still storing hold
    // back.
    filesystem::PublishedState state;
    filesystem::ShownLength shown;

    // Whether the format refuses to change the bytes (Entry::readOnly), and the permission bits.
    // The owner's write bit is checked when a channel is served, not at each write, so a file made
    // read-only goes on being written through what was opened for writing before, as POSIX has it.
    bool readOnly = false;
    uint16_t mode = 0;

    // Whether the bytes must be produced rather than read from where the format says. See
    // Format::fetch.
    bool compressed = false;

    // The parent directory and the name the file has there, needed to change it: for some formats
    // its length and first block are in the parent's entry, and the inode alone cannot find it.
    // Meaningless once the file is an orphan, which formats find by inode; see placeOf.
    Inode parent = 0;
    std::string name;

    // How far into the pageset the file's bytes reach. Not the length: pagesets are whole pages.
    // Kept so growing the file can tell whether the existing pages suffice.
    uint64_t extent = 0;

    // Runs that may become dirty. Collecting a dirty page revokes its grant, so its next write asks
    // again. A clean page in the same run keeps its grant and stays here until it is written,
    // unless the volume holds so much that it takes such grants back (drain).
    //
    // A run here is also allocated, so a page in one is granted again without asking the format.
    // One asked about again after its grant was taken back keeps what it was allocated, so
    // File.allocate can grant ahead of a store that has yet to come.
    //
    // Every page the kernel holds as granted is in a run here, since writeback collects only these.
    // Dropping a run without collecting it therefore withdraws the kernel's grants as well; see
    // resizeLocked. A released orphan's and a withdrawn volume's runs are the exception: nothing
    // writes their pages back again, so the grants left in the kernel lead nowhere (releaseOrphan,
    // detach).
    filesystem::GrantedRuns granted;

    // A collected run stays here if its write fails. Collection makes the cached page clean and
    // reclaimable, so retrying from the page is unsafe; the staging bytes must be retained.
    struct Pending {
      uint64_t offset = 0;
      uint64_t length = 0;
      uint64_t dirty = 0;
      std::vector<uint8_t> bytes;
    };
    std::vector<Pending> pending;

    // Bytes collected while they are on their way to the volume: clean in memory like those of
    // `pending`, so that their pages may go before the volume has them.
    struct Sending {
      uint64_t offset = 0;
      uint64_t length = 0;
      uint64_t dirty = 0;
      const uint8_t *const *bytes = nullptr;
    };
    std::list<Sending> sending;

    // Copies of the pages of a range that were collected and may not be on the volume yet, which
    // would give what they held before. `at` is into the range.
    struct Unsent {
      uint64_t at = 0;
      std::vector<uint8_t> bytes;
    };
    std::vector<Unsent> unsent(uint64_t offset, uint64_t length) const;

    // Reads of the file from the volume under way, and whether a page of what each reads has been
    // collected since it started.
    struct Reading {
      uint64_t offset = 0;
      uint64_t length = 0;
      bool overtaken = false;
    };
    std::list<Reading> readings;

    // Held for a whole pass over the file (writeBack), and taken before writeLock.
    base::AsyncMutex passing;

    // Whether bytes collected are on their way to the volume, so that the file holds something
    // unwritten though no run or pending copy says so.
    bool writing = false;
    bool unwritten() const { return writing || !granted.empty() || !pending.empty(); }

    // A size change must wait for any collected bytes to reach their old blocks. A pager write
    // grant must also wait, since it may change the format's allocation while writeback uses it.
    base::AsyncMutex writeLock;

    // Whether the name this was opened as was removed, or the volume withdrawn. Marked rather than
    // removed, since holders of its pages still have them; stale means it is not handed out again
    // and no directory hears of it.
    //
    // This matters because formats number files by location: a removed file's blocks are freed, and
    // the next file created may get the same blocks and number. Matching against this entry would
    // hand out the removed file.
    bool stale = false;

    // Whether a program has stored into it through a mapping since nothing last had it open or
    // mapped, which no channel says of its caller. See Volume::writing.
    bool stored = false;

    // Whether the name was removed while the format keeps the storage (Format::orphan), so the file
    // goes on being read and written by whoever has it, as POSIX unlink requires. Released once
    // nothing can reach it; see unreachable.
    bool orphaned = false;

    // An orphan's progress toward release: a task is waiting for the pages to go unused, a release
    // is under way, or the storage is free and the pages closed.
    bool watching = false;
    bool releasing = false;
    bool released = false;

    // Its byte-range locks, made by the first File.openLocks. Each FileLocks channel keeps a
    // reference, so the locks are not tied to the cached copy's lifetime.
    std::shared_ptr<LockState> locks;

    // Its readers going through it in order, at most kStreams, and when each was last used, for
    // reading ahead (Format::readAhead); and how many times what was read ahead was dropped, which
    // a fault waiting for a chunk checks before giving it to the kernel.
    std::vector<Stream> streams;
    uint64_t streamUses = 0;
    uint64_t aheadDrops = 0;

    // Whether File.prefetch has read the file once, which it does at most once while the volume is
    // mounted.
    bool prefetched = false;
  };

  // What every file's granted runs come to, which is at least what the kernel holds dirty of them,
  // and what writers let in are about to add. Before `files`, which count in it to their end.
  uint64_t unwritten = 0;
  uint64_t entering = 0;

  std::vector<std::unique_ptr<File>> files;

  // Every file not stale, by inode where it has one and by its directory and name, so that finding
  // one does not walk every file the volume has opened: a browser's cache opens tens of thousands,
  // and nothing leaves `files`. Changed only through indexFile and unindexFile; see placeFile.
  std::unordered_multimap<Inode, size_t> filesByInode;
  std::multimap<std::pair<Inode, std::string>, size_t> filesByPlace;

  // Whether the volume is read-only.
  bool readOnly = true;

  // Whether a read-only volume is a replica on a writable device, which its format may still write
  // for itself (Format::replica): snapshots forgotten, copies scrubbed, streams received.
  bool maintains() const {
    Replica replica;
    return !reader->readOnly() && format->replica(replica);
  }

  // Counted up each time the volume serves nothing it served before, as after receiving a stream:
  // a channel served before answers kCanceled, as on a volume that went.
  uint64_t epoch = 0;

  // Lets go of every file and directory served, as a volume that went does: their channels answer
  // kCanceled and their pages are taken back. The volume is served again from its root.
  void withdrawServed();

  // Decoded directories, keyed the same way. A directory is read when opened rather than when first
  // queried, so every handler can answer without waiting.
  struct Directory {
    Inode inode = 0;
    std::vector<Entry> entries;

    // The modification time from the parent's entry, as for File. Zero for the root, which has no
    // parent entry. The mode too, and for the root what the format read while probing.
    uint64_t modified = 0;
    uint16_t mode = kDirectoryMode;
    bool readOnly = false;

    // Whether the owner may add, remove and rename names here.
    bool writable() const { return !readOnly && (mode & kOwnerWrite); }

    // The directory holding this one, zero for the root. Every directory is opened from its parent,
    // and held ones are never dropped, so the chain of these reaches the root through held
    // directories. A move keeps it current; it is how a move is kept from putting a directory
    // inside itself.
    Inode parent = 0;

    // As for File: a removed directory's blocks can be reused by a new directory, and this would
    // then show the wrong contents.
    bool stale = false;

    // When the format last listed it, which on a volume changed elsewhere decides when it is
    // listed again; see current().
    base::Deadline listed{};

    // Whether the format said it, or a file in it, changed (Format::Break), so that its next use
    // lists it again whatever its listing's age or lease.
    bool outdated = false;

    // Whether listen() is waiting for the format to say something here changed elsewhere; how many
    // channels have watched the directory and are still open, which it waits for; and whether the
    // last of them closing ended what it waits on (unwatched()).
    bool listening = false;
    unsigned watchers = 0;
    bool quieted = false;

    // Change history for Directory.watch.
    Changes changes;

    // The names here being changed, or waiting to be; see claim(). Names differing only in case are
    // one, as they are to create().
    struct Turn {
      explicit Turn(base::Executor &executor) : taken(executor) {}
      base::AsyncMutex taken;
      unsigned claims = 0;
    };
    struct NameOrder {
      bool operator()(const std::string &left, const std::string &right) const {
        return filesystem::compareNames(left, right) < 0;
      }
    };
    std::map<std::string, Turn, NameOrder> turns;
  };

  std::vector<std::unique_ptr<Directory>> directories;

  // A name in a directory, held while it is changed. Move-only; a moved-from one holds nothing.
  class Claim {
  public:
    Claim() = default;
    Claim(Directory &directory, const std::string &name, base::AsyncMutex::Guard held)
        : directory_(&directory), name_(name), held_(std::move(held)) {}
    Claim(Claim &&other) noexcept
        : directory_(std::exchange(other.directory_, nullptr)), name_(std::move(other.name_)),
          held_(std::move(other.held_)) {}
    Claim &operator=(Claim &&other) noexcept {
      if (this != &other) {
        std::destroy_at(this);
        std::construct_at(this, std::move(other));
      }
      return *this;
    }
    ~Claim();

  private:
    Directory *directory_ = nullptr;
    std::string name_;
    std::optional<base::AsyncMutex::Guard> held_;
  };

  // Waits until no other change is being made to a name, and keeps others from starting until the
  // claim goes. Whether the name exists is looked up in the directory's entries, and the format
  // then suspends, so without this two callers making one name would both find it missing, and the
  // second would hear that the format failed rather than that the name exists. Opening a name does
  // not wait. See services/files.md#changing-one-name-at-once.
  //
  // A caller claiming two names claims them in order, by directory and then by name, so that no two
  // callers each wait for what the other has; and claims before it takes a file's write lock.
  base::Async<Claim> claim(Directory &directory, const std::string &name);

  // One served channel and the service answering it. The server is declared after its service so
  // it is destroyed first.
  template <typename Service, typename Server> struct Served {
    std::unique_ptr<Service> service;
    std::unique_ptr<Server> server;

    // The object ID of the end served here, which is what the caller's end reports as its peer.
    uint64_t channel = 0;

    // The caller has gone and no call is still being answered, so destroying this is safe.
    bool over() const { return server->finished() && server->idle(); }
  };

  // Every channel served and not yet reaped. Reaped when the next of its kind opens, since a
  // finished server can still have calls in flight, and nothing is told when the last ends.
  std::vector<Served<DirectoryService, rpc::Directory::Server>> directoryChannels;
  std::vector<Served<FileService, rpc::File::Server>> fileChannels;

  // How many of each were left after the last reaping. A list is reaped once it has doubled since,
  // rather than on every open, which would look through every channel a busy program holds open
  // each time it opens another: reaping costs a constant amount for each channel opened.
  size_t directoryChannelsKept = 0;
  size_t fileChannelsKept = 0;
  LockChannels lockChannels;

  // Both defined at the end of this file, where the services are complete types; the constructor
  // must be able to unwind, which destroys those vectors.
  State(base::Executor &running, std::unique_ptr<Format> reading, std::unique_ptr<Reader> volume);
  ~State();

  // The file at an inode, opened on first request; the index is the pager key.
  //
  // Opening one file twice returns the same entry, so the cache holds one copy however many
  // programs use it. Matched by inode where the format has one, otherwise by record location. That
  // matters for empty files: FAT identifies a file by its first block, and every empty file would
  // otherwise be the same one.
  size_t openFile(Inode parent, const Entry &entry);

  // A directory's entries, read on first request, described by its parent's entry, or for the
  // root by the format. `parent` is the directory it was opened from. None if the format could not
  // list it, with why in `status`.
  base::Async<Directory *> openDirectory(Inode inode, uint64_t modified, uint16_t mode,
                                         bool readOnly, Inode parent, SystemCallError &status);

  // A channel to `directory`, through which nothing can be changed if `restricted`; see
  // Directory.restrict.
  ChannelHandle serveDirectory(Directory &directory, bool restricted = false);

  // The directory a channel leads to, if its far end is one this volume serves: `peer` is the
  // channel's ChannelInfo.peerId. Null for anything else, a channel to another volume included.
  // `restricted` says whether the channel is read-only.
  Directory *servedDirectory(uint64_t peer, bool &restricted);

  // The held directory with an inode, if any.
  Directory *heldDirectory(Inode inode) const;

  // Whether `directory` is `ancestor` or below it, following parents through held directories.
  // True too if the chain is broken, which would make the answer unknown.
  bool within(const Directory &directory, Inode ancestor);

  // A channel to a file, which may not write it if `restricted`, nor map it at all unless
  // `readable`.
  ChannelHandle serveFile(size_t index, bool restricted = false, bool readable = true);

  // The file service answering a channel whose far end is one this volume serves: `peer` is the
  // channel's ChannelInfo.peerId. Null for anything else.
  FileService *servedFile(uint64_t peer);

  // A file no directory names from the start, as Format::draft made it: an orphan, released once
  // nothing reaches it, as one whose name was removed is.
  size_t openOrphan(const Entry &entry);

  // File.exchange: writes both back, has the format swap what they hold, and drops the pages each
  // had cached, so they are read afresh. kNoMemory if writing back failed, and kUnexpected if the
  // format refused.
  base::Async<SystemCallError> exchange(size_t one, size_t other);

  // File.cloneFrom: writes both back, has the format make `into` hold what `from` does, and drops
  // the pages `into` had cached. kNoMemory if writing back failed, and kInvalid if the format
  // refused, as for a file it does not clone.
  base::Async<SystemCallError> clone(size_t from, size_t into);

  // File.copyRange: writes both files back, has the format copy the range from `source`'s file
  // `from` into this volume's file `into`, and drops the pages `into` had cached. `copied` is zero
  // at the end of `from`. kNoMemory if writing back failed, and otherwise what the format answers.
  base::Async<SystemCallError> copyRange(State &source, size_t from, uint64_t fromOffset,
                                         size_t into, uint64_t offset, uint64_t length,
                                         uint64_t &copied);

  // The volumes besides this one File.copyRange copies from; see Volume::copyAlsoFrom.
  std::function<std::vector<State *>()> copiedFrom;

  // File.punchHole: has the format free a file's whole pages [offset, offset + length), then drops
  // their grants and cached pages, written back or not. kBusy for a program or library something
  // runs, kNoMemory if a run waiting to be written again could not be, and kUnexpected if the
  // format refused, which leaves the file as it was.
  base::Async<SystemCallError> punch(size_t index, uint64_t offset, uint64_t length);

  // Where the format finds a file: its directory and name, or its inode alone once it is an orphan.
  static Place placeOf(const File &file);

  // The cached file a directory's name refers to, if one is open. Not an orphan or a removed file,
  // which no name reaches.
  std::optional<size_t> findFile(Inode directory, const std::string &name) const;

  // The files not stale in a directory, by index, in order of name. A copy, so the caller may await
  // while using it.
  std::vector<size_t> filesIn(Inode directory) const;

  // Adds a file that is not stale to the indexes above, or removes it. Any change to a file's
  // inode, directory, name or staleness goes between the two, as placeFile's does.
  void indexFile(size_t index);
  void unindexFile(size_t index);

  // Gives a file that is not stale a new directory, name or inode.
  void placeFile(size_t index, Inode parent, std::string name, Inode inode);

  // Removes a claimed name from a directory. A regular file becomes an orphan the format keeps
  // until nothing uses it, which for a file nothing has open is at once; anything else is removed
  // outright. Answers why if the format refused.
  //
  // The directory's entry goes as soon as the format has removed the name, before this suspends
  // again: opening the name by it would serve an inode that means nothing any more, or by then
  // another file.
  base::Async<SystemCallError> unlink(Directory &directory, const Entry &entry);

  // What follows a regular file's name being removed with its storage kept (Format::orphan, or a
  // rename that replaced it): the cached copy, if one is open, goes on as an orphan. `cached` is
  // findFile's answer for the name once the format has removed it. freeOrphan then frees the
  // storage at once if nothing has the file. Always true; a failure to free the storage is logged,
  // since the name is gone either way.
  void orphaned(std::optional<size_t> cached, Inode orphan);
  base::Async<bool> freeOrphan(std::optional<size_t> cached, const std::string &name, Inode orphan);

  // Whether nothing can reach a file's pages any more: no File channel to it has a caller, since
  // one could map them, and the kernel reports no handle or mapping holds them (kSignalUnused). A
  // channel whose caller closed it counts as gone even before its server notices, since a program
  // closes a file and then removes it, and the two channels are read independently.
  bool unreachable(size_t index) const;

  // The second half of that: whether no handle or mapping holds the file's pages.
  bool unmapped(size_t index) const;

  // Whether a File channel's caller still has its end.
  static bool attended(const Served<FileService, rpc::File::Server> &served);

  // The path from the root of what `parent` holds under `name`.
  std::string pathOf(Inode parent, std::string name) const;

  // Releases an orphan if nothing can reach it any more, and otherwise waits until nothing can.
  // Called whenever that may have changed: when the file becomes an orphan, when one of its
  // channels ends, and when the kernel reports its pages unused.
  void reapOrphan(size_t index);
  base::Task watchOrphan(size_t index);
  base::Task releaseLater(size_t index);

  // Frees an orphan's storage and closes its pages.
  base::Async<bool> releaseOrphan(size_t index);

  // A File channel's caller has gone.
  void fileChannelEnded(size_t index);

  base::Task serve();

  // Answers a read request for a run of a file's pages, which the page at `fault` was needed for.
  base::Task fill(size_t index, uint64_t offset, uint64_t length, uint64_t fault);

  // Reading ahead (Format::readAhead). aheadWindow is how far ahead a file's readers are read,
  // none while it is being written; fillAhead answers a fault from what was read ahead of the
  // reader that made it, true if it did, and reads further ahead; noted records a fault filled the
  // ordinary way, which starts reading ahead for the second of a reader's faults in order;
  // readAhead keeps a reader's chunks coming up to its window; fetchAhead reads one chunk; and
  // dropAhead forgets everything read ahead of a file, as its pages go or it is written.
  uint64_t aheadWindow(const File &file) const;
  base::Async<bool> fillAhead(File &file, uint64_t offset, uint64_t length);
  void noted(File &file, uint64_t offset, uint64_t length);
  void readAhead(File &file, Stream &stream);
  base::Task fetchAhead(size_t index, std::shared_ptr<Chunk> chunk);

  // File.prefetch: reads [offset, offset + length) of a file into its pages, once per file, by
  // kPrefetchWorkers coroutines taking the next piece in turn, each as large as the background
  // buffer it reads into (Reader::claimBackground), so the fills faults make neither wait for a
  // buffer nor queue at the device behind it.
  struct Prefetch {
    size_t index = 0;
    uint64_t next = 0;
    uint64_t end = 0;
  };
  void prefetch(size_t index, uint64_t offset, uint64_t length);
  base::Task prefetchPieces(std::shared_ptr<Prefetch> job);
  void dropAhead(File &file);

  // Answers a write request: has the format allocate space, then tells the kernel the write may
  // proceed. A full volume is detected here, before the write happens.
  base::Task permit(size_t index, uint64_t offset, uint64_t length);

  // Gives the kernel the pages of a run that could not be read whole, a page at a time from `fault`
  // up to `end`, until one cannot be read alone either. Returns where that one is, or `end`.
  // `scratch` is the buffer the whole was read into.
  base::Async<uint64_t> salvage(File &file, uint64_t fault, uint64_t end, const Held &scratch);

  // Reads `length` bytes of a file at `offset`, a page boundary, into `into`, zeroed first, with
  // what lies past the file's end left zero: from the format for a compressed file or a format that
  // moves its bytes itself, and otherwise from the device into `device`, a buffer of the reader's
  // that `into` is the memory of. False if they could not be read.
  //
  // readBytes gives what the file holds, for its pages: what was collected and may not be on the
  // volume yet included. readStored gives what the volume holds.
  base::Async<bool> readBytes(File &file, uint64_t offset, uint64_t length, uint8_t *into,
                              const Held *device);
  base::Async<bool> readStored(File &file, uint64_t offset, uint64_t length, uint8_t *into,
                               const Held *device);

  // Gives the kernel a run of a file's pages from a buffer. The kernel skips a page already
  // present, which File.allocate supplies past a file's old end while a fill of the same page can
  // be under way, and a page a fault had while a prefetch read it.
  bool supplyPages(File &file, uint64_t offset, const base::PagesetRef &from, uint64_t at,
                   uint64_t length);

  // Holding writers back: see services/files.md#holding-writers-back and unwritten.h.
  //
  // A writer let in to dirty some bytes, which count against the volume's limit until they are
  // among the runs granted, or it gives up. False for one refused, since what the volume holds
  // cannot be written.
  class Entering {
  public:
    Entering() = default;
    Entering(uint64_t &entering, uint64_t bytes) : entering_(&entering), bytes_(bytes) {
      entering += bytes;
    }
    Entering(const Entering &) = delete;
    Entering &operator=(const Entering &) = delete;
    Entering(Entering &&other) noexcept { *this = std::move(other); }
    Entering &operator=(Entering &&other) noexcept {
      std::swap(entering_, other.entering_);
      std::swap(bytes_, other.bytes_);
      return *this;
    }
    ~Entering() {
      if (entering_) {
        *entering_ -= bytes_;
      }
    }

    bool refused() const { return !entering_; }

  private:
    uint64_t *entering_ = nullptr;
    uint64_t bytes_ = 0;
  };

  // Lets a writer in to dirty `length` bytes of a file: at once while the volume holds little, more
  // slowly the more it holds, and at its limit once some has been written. Called without the
  // file's write lock, which writing back needs.
  base::Async<Entering> enter(size_t index, uint64_t length);

  // What all of this volume may hold, and what every volume's files hold dirty in bytes, as the
  // kernel said at most kLimitsLast ago.
  void measure();
  filesystem::UnwrittenLimits limits;
  uint64_t dirtyEverywhere = 0;
  base::MonotonicClock::time_point measured{};
  filesystem::WritePace pace;

  // Writes back the files holding the most, one task at a time, until the volume holds well under
  // where that starts, taking back the grants of pages not written, which count as held. Wakes the
  // writers waiting in enter() after each piece written by any pass, and at its end. `stuck` says
  // it ended because none of it could be written.
  void startDraining();
  base::Task drain();
  bool draining = false;
  bool stuck = false;
  base::Waiters drained{executor};

  // Has the format allocate the pages of a page-aligned run inside the file that no grant covers,
  // and records those before `granting` as granted, by default all. The caller holds the file's
  // write lock and tells the kernel.
  //
  // If the volume is full, writes the file back and tries again once. A format may hold the blocks
  // its earlier allocations replaced until writeback settles the replacements; see
  // services/storage.md.
  base::Async<bool> allocateUngranted(size_t index, uint64_t offset, uint64_t length,
                                      uint64_t granting = UINT64_MAX);

  // Sets a file's modification time to now for a write, unless the volume did within the same
  // second. A failure leaves the time as it was rather than failing the write. The caller holds the
  // file's write lock.
  base::Async<bool> date(File &file);

  // A range File.allocate prepares, and what it answers.
  struct Range {
    uint64_t offset = 0;
    uint64_t length = 0;
    bool append = false;

    // The File channel that stores into the range next, if one does, and the page it reports in.
    const void *holder = nullptr;
    filesystem::StoredReports *reports = nullptr;

    // Whether growth is held for it, to be reported stored in its page when that reaches
    // `generation`; zero if there is no page.
    bool holding = false;
    uint64_t generation = 0;

    // How much of the range's end the holder has still to ask for before storing there, and where
    // the file ended before it.
    uint64_t rest = 0;
    uint64_t past = 0;
  };

  // File.allocate: grows the file to reach the range and allocates it. Returns kNoMemory with the
  // length unchanged if the volume is full. For a holder, also lets it in (enter), dates the file,
  // holds growth past what is shown, and grants the first kAtOnce of the range; prepareMore grants
  // what follows, a part at a time, and answers kOutOfBounds if the file no longer reaches it.
  // kUnexpected for a holder refused.
  base::Async<SystemCallError> prepare(size_t index, Range &range);
  base::Async<SystemCallError> prepareMore(size_t index, Range &range);

  // Gives the kernel the pages of [from, to) that hold nothing yet as zeroes, rather than leaving
  // them to fault: otherwise each would cost a fill and then a write request, two round trips for a
  // page this already knows the contents of. One present already is left as it is.
  base::Async<bool> supplyZeroes(File &file, uint64_t from, uint64_t to);

  // Lets pages already granted here be written without asking.
  void allowWrites(File &file, uint64_t offset, uint64_t length);

  // Shows the ranges of a file its writers have reported stored in their pages since it was last
  // looked at (ShownLength::settle). Called wherever the length is shown, so a description asking
  // is shown everything stored.
  void settle(File &file);

  // Publishes what the ranges held now show of the file, after one was held or confirmed, and
  // tells the directory's watchers if more is shown than `before`.
  void showHeld(File &file, uint64_t before);

  // Writes back a file's dirty granted pages while retaining clean grants for later writes: all of
  // them, or the oldest `most` bytes of its runs. With `withdraw`, clean grants go too.
  //
  // writeBack is a pass over what the file holds as it starts, pieceSize() at a time, each piece
  // under the file's write lock, which writers get in between. writeBackLocked is for a caller
  // holding the lock, and keeps it. Both write pieces with writePiece, which takes `most` bytes of
  // runs and sets `wrote` if any were dirty, and finish with wroteBack.
  base::Async<bool> writeBack(size_t index, uint64_t most = UINT64_MAX, bool withdraw = false);
  base::Async<bool> writeBackLocked(size_t index);
  base::Async<bool> writePiece(File &file, uint64_t most, bool withdraw, bool &wrote);
  void wroteBack(File &file, bool wrote);

  // How much is written back at a time: kAtOnce, or as much as the format has on its way at once.
  uint64_t pieceSize() const;

  // Writes what writePiece collected.
  //
  // `plain` is what was collected, kept apart from `scratch` when the format may encrypt in it, and
  // otherwise `scratch` itself, until a run is placed under a key: then it is copied to `kept`
  // first, and `plain` points there.
  base::Async<bool> writeCollected(File &file, const Held &scratch, const uint8_t *&plain,
                                   std::vector<uint8_t> &kept, uint64_t at, uint64_t length,
                                   uint64_t dirty, uint64_t limit);

  // Writes back every open file, as the timer below does.
  base::Async<bool> flushEverything();
  base::Task flusher();

  // Has the format discard what its last commit freed (Format::discardFree), apart from the timer,
  // whose writeback would otherwise wait for a pass that goes on only while the volume is idle.
  // `discarding` keeps it to one pass at a time.
  base::Task discardPass();
  bool discarding = false;

  // Has the format scrub the volume when a pass is due (Format::scrub), as a task of its own for
  // the same reason, and one at a time.
  base::Task scrubPass();
  bool scrubbing = false;

  // Has the format go on with a conversion to another key (Format::convertPass), as a task of its
  // own, one at a time, and not while what was being written when it started may not yet have been
  // written back (`settled`): that went to the device under the old key.
  //
  // One that stopped, as for want of free space, is asked again a minute later at the soonest.
  void startConverting();
  base::Task convertPass();
  bool converting = false;
  bool settled = true;
  base::MonotonicClock::time_point convertRetry{};

  // Sets a file's length, growing its pages if needed. kBusy for shortening a program or library
  // something is running; kNoMemory for anything else that fails.
  base::Async<SystemCallError> resize(size_t index, uint64_t size);
  base::Async<SystemCallError> resizeLocked(size_t index, uint64_t size);

  // Starts the flush timer on the first change, to a file or to a name, rather than at mount, so a
  // volume nothing writes to never wakes up. A name change alone must start it, or a link or
  // directory made on a volume no file is written to would reach it only when the system stops.
  void startFlushing();

  // Rereads a directory after a change so what is served next is current.
  base::Async<bool> refresh(Directory &directory);

  // Lists a directory of a volume changed elsewhere again if its listing is kListingLifetime old
  // or more (kHeldListingLifetime while the format holds it), or a break outdated it, before a
  // name in it is looked up. False if it can no longer be listed, as when it was removed. Does
  // nothing on any other volume, whose directories change only through it.
  base::Async<bool> current(Directory &directory);

  // Drops a file's cached pages, which something other than this volume changed, and makes room
  // for `size` bytes, so the next access reads what the format now holds.
  void forgetPages(File &file, uint64_t size);

  // On a volume changed elsewhere, while something watches a directory: lists it again whenever
  // the format says something there changed (Format::awaitChange), which tells the watchers, until
  // nothing watches it or the format can no longer say. A later watch starts it again.
  base::Task listen(Directory &directory);

  // The last channel that watched a directory closed: ends what listen() waits on
  // (Format::stopAwaiting), unless a watch comes again first.
  void unwatched(Directory &directory);
  base::Task stopAwaiting(Inode directory);

  // On a volume changed elsewhere, from mounting on: does what each break the format reports asks
  // (Format::awaitBreak), each beside the others, and answers it.
  base::Task awaitBreaks();
  base::Task broken(Format::Break done);

  // After a name in a directory changed: its entries as the format lists them. `removed` is a
  // stored spelling gone, and `added` the entry the format gave for a name it made, which replaces
  // one spelled the same in another case. Only that entry changes where the format gives entries as
  // it lists them (Format::entriesAsListed); otherwise the directory is listed again.
  base::Async<bool> changeEntries(Directory &directory, const std::string *removed,
                                  const Entry *added);

  // Applies what the format reported about a file after changing it to every cached copy: the file
  // and its parent directory's entry.
  //
  // Written through rather than reread, since the format just reported what it wrote and relisting
  // would cost a directory read per write. The copies must not disagree: a stale parent entry would
  // be handed to the next caller opening the file, describing it as it was before the write.
  void record(File &file, const Entry &updated);

  // Takes what a file takes on the volume from the format after writing it back
  // (Format::allocated) into the same copies, where it changed.
  void recount(File &file);

  // Records a change to a name in the given directory and wakes watchers. Nothing is recorded if
  // the directory is not held, since nothing can be watching an unopened directory.
  //
  // Changes are recorded once the served state reflects them, so a watcher looking as soon as it
  // wakes sees the new state.
  void changed(Inode directory, const std::string &name, ::ChangeKind kind);

  // Marks a removed directory's cached copy stale, so it is not handed out again and its watchers
  // are told it is gone. Files are not forgotten but orphaned; see unlink.
  void forget(Inode removed);

  // The current time in seconds since the epoch, for a record being written. Zero if unknown, the
  // same as formats that record no times.
  uint64_t now() const;

  // Set once the flush timer is running, so mounting twice does not start two.
  bool flushing = false;

  // Held by a rename that moves a name into another directory, from checking that a directory is
  // not being moved inside itself until the move is made, so two moves cannot together make a
  // loop.
  base::AsyncMutex moving{executor};
};

// A directory, and everything a caller holding it can reach. A restricted one changes nothing and
// opens nothing that can; see Directory.restrict.
class DirectoryService : public rpc::Directory::Service {
public:
  DirectoryService(Volume::State &volume, Volume::State::Directory &directory, bool restricted)
      : volume_(volume), directory_(directory), restricted_(restricted), epoch_(volume.epoch) {}

  base::rpc::Handled open(OpenContext context) override {
    if (!available(context) || !searchable(context) || !co_await current(context)) {
      co_return;
    }
    const auto *entry = findEntry(directory_.entries, context.params().getName().cStr(), false);
    if (!entry) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // A symbolic link is refused rather than opened as a file containing its target, which would
    // give the caller the path instead of what it names. kInvalid is also what opening a directory
    // as a file returns, with the same meaning. A caller that can follow links calls readLink next.
    if (entry->symlink()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    // Readable and writable only as the owner may read and write the file now, which a later
    // change of mode leaves as it was for this channel.
    context.handles.file = base::Channel(
        volume_.serveFile(volume_.openFile(directory_.inode, *entry),
                          restricted_ || !entry->writable(), (entry->mode & kOwnerRead) != 0));
    context.reply();
    co_return;
  }

  base::rpc::Handled restrict(RestrictContext context) override {
    if (!available(context)) {
      co_return;
    }
    context.handles.directory = base::Channel(volume_.serveDirectory(directory_, true));
    context.reply();
    co_return;
  }

  base::rpc::Handled flush(FlushContext context) override {
    if (!available(context)) {
      co_return;
    }
    if (!co_await volume_.format->sync(*volume_.reader, directory_.inode)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled create(CreateContext context) override {
    if (!available(context) || !searchable(context)) {
      co_return;
    }
    std::string name = context.params().getName().cStr();
    auto directory = context.params().getDirectory();

    if (readOnly()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    // Names are UTF-8 (library/text.md). One a volume written elsewhere already holds can still be
    // opened, removed and renamed from; none is made.
    if (!text::valid(name)) {
      context.fail(SystemCallError::kIllegalSequence);
      co_return;
    }

    auto claim = co_await volume_.claim(directory_, name);
    if (!available(context)) {
      co_return;
    }

    if (findEntry(directory_.entries, name.c_str(), false) ||
        findEntry(directory_.entries, name.c_str(), true)) {
      context.fail(SystemCallError::kExists);
      co_return;
    }

    Entry made;
    auto mode = static_cast<uint16_t>(context.params().getMode() & kModeBits);
    if (auto status = co_await volume_.format->create(*volume_.reader, directory_.inode, name,
                                                      directory, mode, volume_.now(), made);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    volume_.startFlushing();

    auto refreshed = co_await volume_.changeEntries(directory_, nullptr, &made);
    directory_.changes.record(name, ::ChangeKind::ADDED);
    if (!refreshed) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    // A directory returns no handle; the caller then uses openDirectory. A call returning either
    // interface could not be typed. A file's channel may write whatever its mode says, as the
    // descriptor open(O_CREAT) returns can.
    if (!directory) {
      context.handles.file =
          base::Channel(volume_.serveFile(volume_.openFile(directory_.inode, made)));
    }

    context.reply();
    co_return;
  }

  // No format holds sockets yet (see services/local-sockets.md#names), so no name here is one.
  base::rpc::Handled bind(BindContext context) override {
    if (!available(context) || !searchable(context)) {
      co_return;
    }
    context.fail(readOnly() ? SystemCallError::kAccessDenied : SystemCallError::kNoCall);
    co_return;
  }

  base::rpc::Handled listen(ListenContext context) override {
    if (available(context)) {
      context.fail(notSocket(context.params().getName().cStr()));
    }
    co_return;
  }

  base::rpc::Handled connect(ConnectContext context) override {
    if (available(context)) {
      context.fail(notSocket(context.params().getName().cStr()));
    }
    co_return;
  }

  base::rpc::Handled createLink(CreateLinkContext context) override {
    if (!available(context) || !searchable(context)) {
      co_return;
    }
    std::string name = context.params().getName().cStr();
    std::string target = context.params().getTarget().cStr();

    if (!volume_.format->links()) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    if (readOnly()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    // A target is a path, so it is UTF-8 as names are.
    if (!text::valid(name) || !text::valid(target)) {
      context.fail(SystemCallError::kIllegalSequence);
      co_return;
    }

    if (!linkTargetFits(target)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    auto claim = co_await volume_.claim(directory_, name);
    if (!available(context)) {
      co_return;
    }

    if (findEntry(directory_.entries, name.c_str(), false) ||
        findEntry(directory_.entries, name.c_str(), true)) {
      context.fail(SystemCallError::kExists);
      co_return;
    }

    Entry made;
    if (auto status = co_await volume_.format->createLink(*volume_.reader, directory_.inode, name,
                                                          target, volume_.now(), made);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    volume_.startFlushing();

    auto refreshed = co_await volume_.changeEntries(directory_, nullptr, &made);
    directory_.changes.record(name, ::ChangeKind::ADDED);
    if (!refreshed) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled rename(RenameContext context) override {
    if (!available(context) || !searchable(context)) {
      co_return;
    }
    std::string name = context.params().getName().cStr();
    std::string to = context.params().getTo().cStr();

    // Where the name goes: this directory, or the one `into` leads to, which must be one this
    // volume serves. Directories are never dropped, so the pointer outlives any suspension.
    auto *into = &directory_;
    if (context.paramHandles.into.valid()) {
      uint64_t peer = 0;
      try {
        peer = context.paramHandles.into.take().peerId();
      } catch (const std::exception &) {
      }

      auto intoRestricted = false;
      into = volume_.servedDirectory(peer, intoRestricted);
      if (into && intoRestricted) {
        context.fail(SystemCallError::kAccessDenied);
        co_return;
      }
      if (!into) {
        context.fail(SystemCallError::kBadFile);
        co_return;
      }
    }
    auto moving = into != &directory_;

    if (readOnly() || !into->writable() || !(into->mode & kOwnerExecute)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    if (moving && !volume_.format->moves()) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    if (!text::valid(to)) {
      context.fail(SystemCallError::kIllegalSequence);
      co_return;
    }

    // Taken before anything is looked up, so what is checked below still holds when the format
    // moves the name. Only a move changes which directory holds which, so a rename within one
    // directory need not wait.
    std::optional<base::AsyncMutex::Guard> movingGuard;
    if (moving) {
      movingGuard.emplace(co_await volume_.moving.lock());
    }

    // Both names, in the order claim() asks for, or the one they are if they differ only in case.
    auto order =
        moving ? ((directory_.inode < into->inode) ? -1 : 1) : filesystem::compareNames(name, to);
    auto first =
        (order <= 0) ? co_await volume_.claim(directory_, name) : co_await volume_.claim(*into, to);
    auto second = !order        ? Volume::State::Claim()
                  : (order < 0) ? co_await volume_.claim(*into, to)
                                : co_await volume_.claim(directory_, name);
    if (!available(context)) {
      co_return;
    }
    if (into->stale) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    const auto *source = findEntry(directory_.entries, name.c_str(), false);
    if (!source) {
      source = findEntry(directory_.entries, name.c_str(), true);
    }
    if (!source) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    const auto *existing = findEntry(into->entries, to.c_str(), false);
    if (!existing) {
      existing = findEntry(into->entries, to.c_str(), true);
    }

    // A destination differing from the source only in case is the source itself, and replacing it
    // would remove it.
    if (existing &&
        (!context.params().getReplace() || (!moving && filesystem::sameName(name, to)))) {
      context.fail(SystemCallError::kExists);
      co_return;
    }

    if (existing && (existing->directory() != source->directory())) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    // A directory cannot go inside itself, which would leave it and everything in it reachable
    // from nothing.
    if (moving && source->directory() && volume_.within(*into, source->inode)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    // Copied before anything suspends, since a refresh can replace the entries these point into.
    auto from = source->name;
    auto isDirectory = source->directory();
    auto replaced = existing != nullptr;
    auto displaced = replaced ? *existing : Entry();

    // A format that cannot replace in the same step has the destination removed first.
    auto replacing = replaced && volume_.format->replaces();
    if (replaced && !replacing) {
      if (auto status = co_await volume_.unlink(*into, displaced);
          status != SystemCallError::kSuccess) {
        context.fail(status);
        co_return;
      }
    }

    // As unlink() does for a file it orphans, a cached copy's grants and length changes wait while
    // its name goes.
    std::optional<base::AsyncMutex::Guard> displacedGuard;
    if (replacing && (displaced.kind == Kind::kFile)) {
      if (auto cached = volume_.findFile(into->inode, displaced.name)) {
        displacedGuard.emplace(co_await volume_.files[*cached]->writeLock.lock());
      }
    }

    Entry renamed;
    Inode orphan = 0;
    if (auto status = co_await volume_.format->rename(*volume_.reader, directory_.inode, name,
                                                      into->inode, to, replacing, renamed, orphan);
        status != SystemCallError::kSuccess) {
      if (replaced && !replacing) {
        (void)co_await volume_.refresh(*into);
        into->changes.record(displaced.name, ::ChangeKind::REMOVED);
      }

      context.fail(status);
      co_return;
    }

    volume_.startFlushing();

    // From here to the entries changing nothing suspends where the format replaces, so nobody opens
    // what the destination was by the entry it had. What it was makes way first, since the renamed
    // file may be spelled the same.
    auto displacedFile = replacing && (displaced.kind == Kind::kFile);
    std::optional<size_t> displacedCached;
    if (displacedFile) {
      displacedCached = volume_.findFile(into->inode, displaced.name);
      volume_.orphaned(displacedCached, orphan);
      displacedGuard.reset();
    } else if (replacing && displaced.directory()) {
      volume_.forget(displaced.inode);
    }

    // A file's own state includes its directory and name, since that is how its record is found. A
    // file open across a rename keeps its pages and follows the new name.
    for (auto index : volume_.filesIn(directory_.inode)) {
      const auto &file = *volume_.files[index];
      if (file.name == from) {
        volume_.placeFile(index, into->inode, to, file.inode);
      }
    }

    if (moving && isDirectory) {
      if (auto *held = volume_.heldDirectory(renamed.inode)) {
        held->parent = into->inode;
      }
    }

    auto refreshed = co_await volume_.changeEntries(directory_, &from, moving ? nullptr : &renamed);
    if (moving) {
      refreshed = co_await volume_.changeEntries(*into, nullptr, &renamed) && refreshed;
    }
    directory_.changes.record(from, ::ChangeKind::REMOVED);
    into->changes.record(to, replaced ? ::ChangeKind::CHANGED : ::ChangeKind::ADDED);
    if (displacedFile) {
      (void)co_await volume_.freeOrphan(displacedCached, displaced.name, orphan);
    }
    if (!refreshed) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled setModified(SetModifiedContext context) override {
    if (!available(context) || !searchable(context)) {
      co_return;
    }
    std::string name = context.params().getName().cStr();

    if (locked()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    // An open file's stores so far are written back first, so a later writeback collecting them
    // cannot date the file past the time set here. See File::dated.
    for (auto index : volume_.filesIn(directory_.inode)) {
      const auto &file = *volume_.files[index];
      if (!file.stale && filesystem::sameName(file.name, name)) {
        (void)co_await volume_.writeBack(index);
      }
    }

    auto claim = co_await volume_.claim(directory_, name);
    if (!available(context)) {
      co_return;
    }

    const auto *found = findEntry(directory_.entries, name.c_str(), false);
    if (!found) {
      found = findEntry(directory_.entries, name.c_str(), true);
    }
    if (!found) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto stored = found->name;

    Entry updated;
    if (auto status = co_await volume_.format->setModified(
            *volume_.reader, Place{directory_.inode, stored, found->inode},
            context.params().getModified(), updated);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    volume_.startFlushing();

    for (auto &entry : directory_.entries) {
      if (filesystem::sameName(entry.name, name)) {
        entry = updated;
        break;
      }
    }

    // Open descriptions carry attributes from their parent's entry. Update every cached copy to
    // match the entry just written, so stat() through an existing descriptor and after reopening
    // agree.
    for (auto index : volume_.filesIn(directory_.inode)) {
      auto &file = *volume_.files[index];
      if (filesystem::sameName(file.name, name)) {
        volume_.record(file, updated);
        file.dated = false;
        file.datedBefore = false;
        file.datedAt = 0;
      }
    }
    if (updated.directory()) {
      for (auto &held : volume_.directories) {
        if (!held->stale && (held->inode == updated.inode)) {
          held->modified = updated.modified;
        }
      }
    }

    directory_.changes.record(stored, ::ChangeKind::CHANGED);
    context.reply();
    co_return;
  }

  // As setModified, refused only by the mount and the channel, since the owner may change the mode
  // of what it may not write.
  base::rpc::Handled setMode(SetModeContext context) override {
    if (!available(context) || !searchable(context)) {
      co_return;
    }
    std::string name = context.params().getName().cStr();

    if (locked()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    auto claim = co_await volume_.claim(directory_, name);
    if (!available(context)) {
      co_return;
    }

    const auto *found = findEntry(directory_.entries, name.c_str(), false);
    if (!found) {
      found = findEntry(directory_.entries, name.c_str(), true);
    }
    if (!found) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (found->symlink()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto stored = found->name;
    auto mode = static_cast<uint16_t>(context.params().getMode() & kModeBits);

    Entry updated;
    if (auto status = co_await volume_.format->setMode(
            *volume_.reader, Place{directory_.inode, stored, found->inode}, mode, updated);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    volume_.startFlushing();

    for (auto &entry : directory_.entries) {
      if (filesystem::sameName(entry.name, name)) {
        entry = updated;
        break;
      }
    }

    // What an open file reports of itself, and a held directory of itself, comes from this entry.
    for (auto index : volume_.filesIn(directory_.inode)) {
      auto &file = *volume_.files[index];
      if (filesystem::sameName(file.name, name)) {
        file.mode = updated.mode;
      }
    }
    if (updated.directory()) {
      for (auto &held : volume_.directories) {
        if (!held->stale && (held->inode == updated.inode)) {
          held->mode = updated.mode;
        }
      }
    }

    directory_.changes.record(stored, ::ChangeKind::CHANGED);
    context.results().setMode(updated.mode);
    context.reply();
    co_return;
  }

  base::rpc::Handled remove(RemoveContext context) override {
    if (!available(context) || !searchable(context)) {
      co_return;
    }
    std::string name = context.params().getName().cStr();

    if (readOnly()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    auto claim = co_await volume_.claim(directory_, name);
    if (!available(context)) {
      co_return;
    }

    const auto *entry = findEntry(directory_.entries, name.c_str(), false);
    if (!entry) {
      entry = findEntry(directory_.entries, name.c_str(), true);
    }

    if (!entry) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // Copied before removal, since the entry it points into is about to go. Open files and watchers
    // know it by its stored spelling.
    auto removed = *entry;
    auto stored = removed.name;

    if (auto status = co_await volume_.unlink(directory_, removed);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    volume_.startFlushing();

    auto refreshed = co_await volume_.changeEntries(directory_, &stored, nullptr);
    directory_.changes.record(stored, ::ChangeKind::REMOVED);
    if (!refreshed) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled info(InfoContext context) override {
    if (!available(context)) {
      co_return;
    }
    context.results().setModified(directory_.modified);
    context.results().setReadOnly(readOnly());
    context.results().setInode(directory_.inode);
    context.results().setChanges(directory_.changes.count());
    context.results().setMode(directory_.mode);
    context.reply();
    co_return;
  }

  base::rpc::Handled watch(WatchContext context) override {
    if (!available(context)) {
      co_return;
    }

    // Changes made elsewhere reach a watcher through listening, which this starts and which lasts
    // while a channel that watched is open.
    if (!watching_) {
      watching_ = true;
      ++directory_.watchers;
    }
    if (volume_.format->changedElsewhere() && !directory_.listening && volume_.active) {
      directory_.listening = true;
      volume_.executor.spawn(volume_.listen(directory_));
    }

    auto seen = context.params().getSeen();
    while ((directory_.changes.count() == seen) && !directory_.stale && volume_.active && !ended_) {
      auto parked = directory_.changes.park(this);
      (void)co_await base::Awaitable(volume_.executor, parked.handle());
    }

    // Nobody to answer.
    if (ended_) {
      co_return;
    }

    if (!available(context)) {
      co_return;
    }

    if (directory_.stale) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    directory_.changes.answer(context.results(), seen);
    context.reply();
    co_return;
  }

  // The caller's channel closed. Resume its parked watches so their frames finish instead of
  // waiting for a change nobody will be told about.
  void end() {
    ended_ = true;
    directory_.changes.release(this);
    if (std::exchange(watching_, false) && !--directory_.watchers) {
      volume_.unwatched(directory_);
    }
  }

  base::rpc::Handled openDirectory(OpenDirectoryContext context) override {
    if (!available(context) || !searchable(context) || !co_await current(context)) {
      co_return;
    }
    std::string wanted = context.params().getName().cStr();
    const auto *entry = findEntry(directory_.entries, wanted.c_str(), true);
    if (!entry) {
      // The converse of open(): a link is not a directory, and saying so lets a walk follow it.
      const auto *other = findEntry(directory_.entries, wanted.c_str(), false);
      context.fail((other && other->symlink()) ? SystemCallError::kInvalid
                                               : SystemCallError::kNotFound);
      co_return;
    }

    auto status = SystemCallError::kSuccess;
    auto *opened = co_await volume_.openDirectory(entry->inode, entry->modified, entry->mode,
                                                  entry->readOnly, directory_.inode, status);
    if (!opened) {
      context.fail(status);
      co_return;
    }

    context.handles.directory = base::Channel(volume_.serveDirectory(*opened, restricted_));
    context.reply();
    co_return;
  }

  base::rpc::Handled walk(WalkContext context) override {
    if (!available(context)) {
      co_return;
    }

    // As openDirectory, a name at a time, with no channel served for those passed through.
    std::vector<std::string> names;
    for (auto name : context.params().getNames()) {
      names.emplace_back(name.cStr());
    }

    Volume::State::Directory *at = &directory_;
    uint32_t consumed = 0;
    for (const auto &name : names) {
      // One that may not be searched stops the walk, and the caller's openDirectory says why, as
      // does one that can no longer be listed.
      if (!(at->mode & kOwnerExecute) || !co_await volume_.current(*at)) {
        break;
      }
      const auto *entry = findEntry(at->entries, name.c_str(), true);
      if (!entry) {
        break;
      }

      // Copied before the open suspends, which a change to `at` may relist meanwhile.
      auto inode = entry->inode;
      auto modified = entry->modified;
      auto mode = entry->mode;
      auto readOnly = entry->readOnly;
      auto status = SystemCallError::kSuccess;
      auto *opened =
          co_await volume_.openDirectory(inode, modified, mode, readOnly, at->inode, status);
      if (!opened) {
        break;
      }

      at = opened;
      ++consumed;
    }

    if (consumed) {
      context.handles.directory = base::Channel(volume_.serveDirectory(*at, restricted_));
    }
    context.results().setConsumed(consumed);
    context.reply();
    co_return;
  }

  base::rpc::Handled readLink(ReadLinkContext context) override {
    if (!available(context) || !searchable(context) || !co_await current(context)) {
      co_return;
    }
    std::string wanted = context.params().getName().cStr();
    const auto *entry = findEntry(directory_.entries, wanted.c_str(), false);
    if (!entry) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (!entry->symlink()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    // Copied before the format call suspends. A concurrent change may refresh the entries
    // meanwhile, but not what this request found.
    auto inode = entry->inode;
    auto modified = entry->modified;
    auto readOnly = !entry->writable();

    std::string target;
    if (!co_await volume_.format->readLink(*volume_.reader, inode, target)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    context.results().setTarget(target.c_str());
    context.results().setModified(modified);
    context.results().setReadOnly(volume_.readOnly || restricted_ || readOnly);
    context.results().setInode(inode);
    context.reply();
    co_return;
  }

  base::rpc::Handled list(ListContext context) override {
    if (!available(context)) {
      co_return;
    }
    if (!(directory_.mode & kOwnerRead)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    // Listed again only at the start, so the batches of one listing come from one.
    if (!context.params().getCursor() && !co_await current(context)) {
      co_return;
    }
    if (!listEntries(context.results(), directory_.entries, context.params().getCursor(),
                     volume_.readOnly || restricted_)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    context.reply();
    co_return;
  }

private:
  template <typename Context> bool available(Context &context) const {
    if (volume_.active && (epoch_ == volume_.epoch)) {
      return true;
    }

    context.fail(SystemCallError::kCanceled);
    return false;
  }

  // Whether no name may be added, removed or renamed here: the volume's or the channel's
  // restriction, or the directory's mode.
  bool readOnly() const { return locked() || !directory_.writable(); }

  // Whether nothing may be changed through this channel, a name's time and mode included.
  bool locked() const { return volume_.readOnly || restricted_; }

  // Whether the names here may be looked up, which the owner's execute bit allows a directory, as
  // POSIX's search permission. Answers kAccessDenied if not. Listing needs the read bit instead.
  template <typename Context> bool searchable(Context &context) const {
    if (directory_.mode & kOwnerExecute) {
      return true;
    }
    context.fail(SystemCallError::kAccessDenied);
    return false;
  }

  // Lists the directory again first if it is on a volume changed elsewhere and its listing is old;
  // see Volume::State::current. Answers kNotFound if it can no longer be listed.
  template <typename Context> base::Async<bool> current(Context &context) {
    if (co_await volume_.current(directory_)) {
      co_return true;
    }
    context.fail(SystemCallError::kNotFound);
    co_return false;
  }

  // What listening on or connecting to `name` meets, since nothing here is a socket: a name that is
  // something else, or none.
  SystemCallError notSocket(const char *name) const {
    auto exists =
        findEntry(directory_.entries, name, false) || findEntry(directory_.entries, name, true);
    return exists ? SystemCallError::kInvalid : SystemCallError::kNotFound;
  }

  Volume::State &volume_;
  Volume::State::Directory &directory_;
  bool restricted_ = false;

  // The volume's epoch when this was served, after which it answers kCanceled.
  uint64_t epoch_ = 0;
  bool ended_ = false;

  // Whether this channel has watched the directory, which counts it among its watchers until it
  // closes.
  bool watching_ = false;

public:
  Volume::State::Directory &directory() { return directory_; }
  bool restricted() const { return restricted_; }
};

// A file: its pages and length.
class FileService : public rpc::File::Service {
public:
  FileService(Volume::State &volume, size_t index, bool restricted, bool readable)
      : volume_(volume), index_(index), restricted_(restricted), readable_(readable),
        epoch_(volume.epoch) {}

  size_t index() const { return index_; }

  // Whether its caller has changed the file.
  bool changed() const { return changed_; }

  base::rpc::Handled info(InfoContext context) override {
    if (!available(context)) {
      co_return;
    }
    auto &file = *volume_.files[index_];
    volume_.settle(file);

    context.results().setSize(file.shown.of(file.size));
    context.results().setAllocated(file.allocated);
    context.results().setModified(file.modified);
    context.results().setReadOnly(readOnly(file));
    context.results().setInode(file.inode);
    context.results().setMode(file.mode);
    context.reply();
    co_return;
  }

  base::rpc::Handled map(MapContext context) override {
    if (!available(context)) {
      co_return;
    }
    if (!readable_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto &file = *volume_.files[index_];

    // Handles move when sent, and this pageset is the cache, so every opener gets a duplicate of it
    // and they share the pages.
    //
    // Write rights only if the volume allows writing and the file is not read-only. This is the
    // outermost check on a read-only mount and cannot be bypassed: pages arrive read-only
    // regardless, and without this right the kernel refuses a writable mapping, so a bug in the
    // write paths below cannot reach the disk.
    auto rights = PagesetRights::kDuplicate | PagesetRights::kTransfer | PagesetRights::kRead |
                  PagesetRights::kExecute;
    if (!readOnly(file)) {
      rights = rights | PagesetRights::kWrite;
    }

    auto shared = file.pages.duplicate(rights);

    context.handles.pages = std::move(shared);

    // A read-only file's length cannot change, so there is nothing to publish.
    volume_.settle(file);
    auto shown = file.shown.of(file.size);
    if (!readOnly(file) && file.state.make(file.shown, file.size, file.modified, file.allocated)) {
      context.handles.state = file.state.share();
    }

    context.results().setOffset(0);
    context.results().setSize(shown);
    context.results().setAllocated(file.allocated);
    context.results().setModified(file.modified);
    context.results().setReadOnly(readOnly(file));
    context.results().setInode(file.inode);
    context.results().setMode(file.mode);
    context.reply();
    co_return;
  }

  // No reply: the method is one-way, and only a hint.
  base::rpc::Handled prefetch(PrefetchContext context) override {
    if (readable_ && volume_.active) {
      volume_.prefetch(index_, context.params().getOffset(), context.params().getLength());
    }
    co_return;
  }

  base::rpc::Handled flush(FlushContext context) override {
    if (!available(context)) {
      co_return;
    }
    if (!co_await volume_.writeBack(index_)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    // Then, for fsync, on the medium rather than merely accepted by the driver. The format decides
    // what that takes, since only it knows whether its last commit already holds the file.
    if (context.params().getDurable() &&
        !co_await volume_.format->sync(*volume_.reader, volume_.files[index_]->inode)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    context.reply();
    co_return;
  }

  // Written back first, so the format has every store made before the call to count.
  base::rpc::Handled version(VersionContext context) override {
    if (!available(context)) {
      co_return;
    }
    if (!co_await volume_.writeBack(index_)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.results().setVersion(
        co_await volume_.format->version(*volume_.reader, volume_.files[index_]->inode));
    context.reply();
    co_return;
  }

  base::rpc::Handled setSize(SetSizeContext context) override {
    if (!available(context)) {
      co_return;
    }
    auto &file = *volume_.files[index_];
    if (readOnly(file)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    changed_ = true;

    // A length set outright is shown whole, whatever writes were storing into the old one.
    file.shown.clear();
    if (auto status = co_await volume_.resize(index_, context.params().getSize());
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    if (!file.stale) {
      volume_.changed(file.parent, file.name, ::ChangeKind::CHANGED);
    }

    context.results().setSize(volume_.files[index_]->size);
    context.reply();
    co_return;
  }

  base::rpc::Handled allocate(AllocateContext context) override {
    if (!available(context)) {
      co_return;
    }
    auto &file = *volume_.files[index_];
    if (readOnly(file)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    changed_ = true;

    auto append = context.params().getAppend();
    auto offset = append ? 0 : context.params().getOffset();
    auto length = context.params().getLength();
    if (offset + length < offset) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    auto store = context.params().getStore();
    Volume::State::Range range{.offset = offset,
                               .length = length,
                               .append = append,
                               .holder = store ? this : nullptr,
                               .reports = &reports_};
    if (context.params().getMore()) {
      range.past = context.params().getPast();
      if (auto error = co_await volume_.prepareMore(index_, range);
          error != SystemCallError::kSuccess) {
        context.fail(error);
        co_return;
      }
      context.results().setSize(file.size);
      context.results().setOffset(offset);
      context.results().setRest(range.rest);
      context.results().setPast(range.past);
      context.reply();
      co_return;
    }

    // What writers reported stored first, this channel's last write among them, so the ranges
    // held stay few.
    volume_.settle(file);

    auto before = file.size;
    if (auto error = co_await volume_.prepare(index_, range); error != SystemCallError::kSuccess) {
      context.fail(error);
      co_return;
    }
    auto held = range.holding;
    auto generation = range.generation;

    // A channel that closed while the range was being prepared confirmed what it held then, and
    // nothing will report this range: confirmed too, it is shown, as closing shows the others.
    if (held && ended_) {
      confirm(0, 0);
      held = false;
      generation = 0;
    }

    // A grown file is a changed one. Growth for a store is reported once it is shown.
    if (!store && !file.stale && (file.size != before)) {
      volume_.changed(file.parent, file.name, ::ChangeKind::CHANGED);
    }

    context.results().setSize(file.size);
    context.results().setOffset(range.offset);
    context.results().setHeld(held);
    context.results().setGeneration(generation);
    context.results().setRest(range.rest);
    context.results().setPast(range.past);
    if (held) {
      context.handles.reports = reports_.handOut();
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled stored(StoredContext context) override {
    auto offset = context.params().getOffset();
    auto end = offset + context.params().getLength();
    if (end > offset) {
      confirm(offset, end);
    }
    context.reply();
    co_return;
  }

  // No reply: the method is one-way, and the page is what confirms; this only has it looked at now.
  base::rpc::Handled reported(ReportedContext context) override {
    if (volume_.active && (epoch_ == volume_.epoch)) {
      volume_.settle(*volume_.files[index_]);
    }
    co_return;
  }

  // The caller's channel closed, so it can no longer map the file, or store into what it held.
  void end() {
    ended_ = true;
    confirm(0, 0);
    volume_.fileChannelEnded(index_);
  }

  // Locks are only the service's record, so a read-only file can be locked too, and an orphan or a
  // withdrawn volume's file keeps its locks for whoever still holds them.
  base::rpc::Handled openLocks(OpenLocksContext context) override {
    auto &file = *volume_.files[index_];
    if (!file.locks) {
      file.locks = std::make_shared<LockState>();
    }

    context.handles.locks = base::Channel(
        volume_.lockChannels.serve(volume_.executor, file.locks, context.params().getProcess()));
    context.reply();
    co_return;
  }

  base::rpc::Handled clone(CloneContext context) override {
    if (!available(context)) {
      co_return;
    }
    context.handles.file = base::Channel(volume_.serveFile(index_, restricted_, readable_));
    context.reply();
    co_return;
  }

  // A file nothing names, beside this one, which its channel's caller writes and then exchanges
  // with this one. See services/files.md#safe-saves.
  base::rpc::Handled draft(DraftContext context) override {
    if (!available(context)) {
      co_return;
    }
    auto &file = *volume_.files[index_];
    if (readOnly(file)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    if (!volume_.format->exchanges()) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    // Its caller's alone to begin with, so no one else's umask applies.
    constexpr uint16_t kDraftMode = 0600;
    Entry made;
    if (!co_await volume_.format->draft(*volume_.reader, file.inode, kDraftMode, volume_.now(),
                                        made)) {
      context.fail(SystemCallError::kNoMemory);
      co_return;
    }
    auto drafted = volume_.openOrphan(made);
    context.handles.file = base::Channel(volume_.serveFile(drafted, false, true));
    context.reply();
    co_return;
  }

  base::rpc::Handled exchange(ExchangeContext context) override {
    if (!available(context)) {
      co_return;
    }
    if (!volume_.format->exchanges()) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    // The other file, which must be one this volume serves, as rename's `into` is.
    uint64_t peer = 0;
    if (context.paramHandles.other.valid()) {
      try {
        peer = context.paramHandles.other.take().peerId();
      } catch (const std::exception &) {
      }
    }
    auto *other = volume_.servedFile(peer);
    if (!other) {
      context.fail(SystemCallError::kBadFile);
      co_return;
    }
    auto &one = *volume_.files[index_];
    auto &two = *volume_.files[other->index()];
    if ((other->index() == index_) || one.released || two.released || one.compressed ||
        two.compressed) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (readOnly(one) || other->readOnly(two)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    changed_ = true;
    if (auto status = co_await volume_.exchange(index_, other->index());
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  // What `from` holds becomes this file's, sharing its blocks where the format can. See
  // services/files.md#clones.
  base::rpc::Handled cloneFrom(CloneFromContext context) override {
    if (!available(context)) {
      co_return;
    }
    if (!volume_.format->clones()) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    uint64_t peer = 0;
    if (context.paramHandles.from.valid()) {
      try {
        peer = context.paramHandles.from.take().peerId();
      } catch (const std::exception &) {
      }
    }
    auto *from = volume_.servedFile(peer);
    if (!from) {
      context.fail(SystemCallError::kBadFile);
      co_return;
    }
    auto &into = *volume_.files[index_];
    auto &source = *volume_.files[from->index()];
    if ((from->index() == index_) || into.released || source.released || source.compressed) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (readOnly(into) || !from->readable()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    changed_ = true;
    if (auto status = co_await volume_.clone(from->index(), index_);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  // Part of what `from` holds is copied into this file by whatever stores them. See
  // services/files.md#copying-within-a-file-system.
  base::rpc::Handled copyRange(CopyRangeContext context) override {
    if (!available(context)) {
      co_return;
    }
    if (!volume_.format->copiesRanges()) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    uint64_t peer = 0;
    if (context.paramHandles.from.valid()) {
      try {
        peer = context.paramHandles.from.take().peerId();
      } catch (const std::exception &) {
      }
    }
    auto *holder = &volume_;
    auto *from = volume_.servedFile(peer);
    if (!from && volume_.copiedFrom) {
      for (auto *other : volume_.copiedFrom()) {
        if ((from = other->servedFile(peer))) {
          holder = other;
          break;
        }
      }
    }
    if (!from) {
      context.fail(SystemCallError::kBadFile);
      co_return;
    }
    auto params = context.params();
    auto fromOffset = params.getFromOffset();
    auto offset = params.getOffset();
    auto length = params.getLength();
    auto &into = *volume_.files[index_];
    auto &source = *holder->files[from->index()];
    if ((fromOffset + length < fromOffset) || (offset + length < offset)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }
    if (into.released || source.released || source.compressed || into.compressed ||
        ((&into == &source) && (fromOffset < offset + length) && (offset < fromOffset + length))) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (readOnly(into) || !from->readable()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    changed_ = true;
    uint64_t copied = 0;
    if (auto status = co_await volume_.copyRange(*holder, from->index(), fromOffset, index_, offset,
                                                 length, copied);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setCopied(copied);
    context.reply();
    co_return;
  }

  // The range's space is freed and reads as zeroes, the length staying. See
  // services/files.md#holes.
  base::rpc::Handled punchHole(PunchHoleContext context) override {
    if (!available(context)) {
      co_return;
    }
    if (!volume_.format->punches()) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    auto &file = *volume_.files[index_];
    auto offset = context.params().getOffset();
    auto length = context.params().getLength();
    if ((offset % kPageSize) || (length % kPageSize) || (offset + length < offset) ||
        file.compressed) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (readOnly(file)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    changed_ = true;
    if (auto status = co_await volume_.punch(index_, offset, length);
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    if (!file.stale) {
      volume_.changed(file.parent, file.name, ::ChangeKind::CHANGED);
    }
    context.reply();
    co_return;
  }

  // Whether `file` may not be changed through this channel: the volume's or the format's
  // restriction, or the channel's own, which includes the owner's write bit when it was opened.
  bool readOnly(const Volume::State::File &file) const {
    return volume_.readOnly || file.readOnly || restricted_;
  }

  // Whether the file may be read through this channel.
  bool readable() const { return readable_; }

private:
  template <typename Context> bool available(Context &context) const {
    if (volume_.active && (epoch_ == volume_.epoch)) {
      return true;
    }

    context.fail(SystemCallError::kCanceled);
    return false;
  }

  // Confirms a range this channel held, or every one with `end` zero, and shows what that reveals.
  void confirm(uint64_t start, uint64_t end) {
    auto &file = *volume_.files[index_];
    auto before = file.shown.of(file.size);
    if (file.shown.confirm(start, end, this)) {
      volume_.showHeld(file, before);
    }
  }

  Volume::State &volume_;
  size_t index_;
  bool restricted_ = false;

  // Whether the owner could read the file when this channel was opened, without which it maps
  // nothing. A file being made is readable whatever its mode, as its writer is writable.
  bool readable_ = true;

  // The volume's epoch when this was served, after which it answers kCanceled.
  uint64_t epoch_ = 0;

  // Where this channel's writer reports the ranges it held stored. Destroyed with the channel,
  // after end() has confirmed whatever it still held.
  filesystem::StoredReports reports_;

  // Whether the caller's channel closed, after which a range allocate holds is confirmed at once.
  bool ended_ = false;

  // Whether the caller has changed the file, or tried to.
  bool changed_ = false;
};

// Takes the whole entry, since everything a file knows about itself comes from it.
size_t Volume::State::openFile(Inode parent, const Entry &entry) {
  // Same number, or same record. The second is for formats whose numbers are not always present:
  // FAT identifies a file by its first block, and an empty file has none, so every empty file would
  // otherwise be one file. The first opened wins where both find one.
  std::optional<size_t> known;
  if (entry.inode) {
    auto [first, last] = filesByInode.equal_range(entry.inode);
    for (auto at = first; at != last; ++at) {
      known = std::min(known.value_or(at->second), at->second);
    }
  }
  if (auto named = findFile(parent, entry.name)) {
    known = std::min(known.value_or(*named), *named);
  }
  if (known) {
    return *known;
  }

  auto size = entry.size;
  auto file = std::make_unique<File>(executor, unwritten);
  file->index = files.size();
  file->inode = entry.inode;
  file->size = size;
  file->allocated = entry.allocated;
  file->modified = entry.modified;
  file->readOnly = entry.readOnly;
  file->mode = entry.mode;
  file->compressed = entry.compressed;
  file->parent = parent;
  file->name = entry.name;

  // At least one page, so an empty file can still be mapped and read as nothing instead of having
  // no pageset. Bytes past `size` in the last page read as zero, which fill() ensures.
  file->extent = size ? roundUp(size, kPageSize) : kPageSize;

  // The key is the index, which request packets carry back, making lookup an array index.
  file->pages = pager.createPageset(files.size(), file->extent);
  files.push_back(std::move(file));
  indexFile(files.size() - 1);
  return files.size() - 1;
}

void Volume::State::record(File &file, const Entry &updated) {
  if ((file.inode != updated.inode) && !file.stale) {
    placeFile(file.index, file.parent, file.name, updated.inode);
  }
  file.inode = updated.inode;
  file.size = updated.size;
  file.allocated = updated.allocated;
  file.modified = updated.modified;
  file.mode = updated.mode;
  file.dated = true;
  file.state.publish(file.shown, file.size, file.modified, file.allocated);

  // No directory names an orphan, and the one it was named in may by now hold another file under
  // the same name.
  if (file.orphaned) {
    return;
  }

  for (auto &directory : directories) {
    if (directory->inode != file.parent) {
      continue;
    }

    for (auto &entry : directory->entries) {
      if (entry.name == file.name) {
        entry.inode = updated.inode;
        entry.size = updated.size;
        entry.allocated = updated.allocated;
        entry.modified = updated.modified;
        entry.mode = updated.mode;
        break;
      }
    }

    break;
  }
}

void Volume::State::recount(File &file) {
  auto taken = format->allocated(file.inode);
  if (!taken || (*taken == file.allocated)) {
    return;
  }
  file.allocated = *taken;
  file.state.publish(file.shown, file.size, file.modified, file.allocated);
  if (file.orphaned) {
    return;
  }

  for (auto &directory : directories) {
    if (directory->inode != file.parent) {
      continue;
    }
    for (auto &entry : directory->entries) {
      if (entry.name == file.name) {
        entry.allocated = *taken;
        break;
      }
    }
    break;
  }
}

void Volume::State::changed(Inode directory, const std::string &name, ::ChangeKind kind) {
  for (auto &held : directories) {
    if (!held->stale && (held->inode == directory)) {
      held->changes.record(name, kind);
      return;
    }
  }
}

void Volume::State::forget(Inode removed) {
  // A directory must be empty to be removed, so no file is cached under it but orphans, which no
  // longer depend on it.
  for (auto &held : directories) {
    if (held->inode == removed) {
      held->stale = true;
      held->changes.wake();
    }
  }
}

Place Volume::State::placeOf(const File &file) {
  if (file.orphaned) {
    return Place{0, std::string(), file.inode};
  }

  return Place{file.parent, file.name, file.inode};
}

std::optional<size_t> Volume::State::findFile(Inode directory, const std::string &name) const {
  auto [first, last] = filesByPlace.equal_range({directory, name});
  std::optional<size_t> found;
  for (auto at = first; at != last; ++at) {
    found = std::min(found.value_or(at->second), at->second);
  }
  return found;
}

std::vector<size_t> Volume::State::filesIn(Inode directory) const {
  std::vector<size_t> found;
  for (auto at = filesByPlace.lower_bound({directory, std::string()});
       (at != filesByPlace.end()) && (at->first.first == directory); ++at) {
    found.push_back(at->second);
  }
  return found;
}

void Volume::State::indexFile(size_t index) {
  const auto &file = *files[index];
  if (file.inode) {
    filesByInode.emplace(file.inode, index);
  }
  filesByPlace.emplace(std::make_pair(file.parent, file.name), index);
}

void Volume::State::unindexFile(size_t index) {
  const auto &file = *files[index];
  auto drop = [index](auto &from, const auto &key) {
    auto [first, last] = from.equal_range(key);
    for (auto at = first; at != last; ++at) {
      if (at->second == index) {
        from.erase(at);
        return;
      }
    }
  };
  if (file.inode) {
    drop(filesByInode, file.inode);
  }
  drop(filesByPlace, std::make_pair(file.parent, file.name));
}

void Volume::State::placeFile(size_t index, Inode parent, std::string name, Inode inode) {
  unindexFile(index);
  auto &file = *files[index];
  file.parent = parent;
  file.name = std::move(name);
  file.inode = inode;
  indexFile(index);
}

Volume::State::Claim::~Claim() {
  if (!directory_) {
    return;
  }

  // Handed to the next in line first, which holds a claim of its own.
  held_.reset();
  auto turn = directory_->turns.find(name_);
  if (!--turn->second.claims) {
    directory_->turns.erase(turn);
  }
}

base::Async<Volume::State::Claim> Volume::State::claim(Directory &directory,
                                                       const std::string &name) {
  auto &turn = directory.turns.try_emplace(name, executor).first->second;
  ++turn.claims;
  co_return Claim(directory, name, co_await turn.taken.lock());
}

base::Async<SystemCallError> Volume::State::unlink(Directory &directory, const Entry &entry) {
  auto drop = [&] {
    std::erase_if(directory.entries, [&](const Entry &held) { return held.name == entry.name; });
  };

  if (entry.kind != Kind::kFile) {
    if (auto status = co_await format->remove(*reader, directory.inode, entry.name);
        status != SystemCallError::kSuccess) {
      co_return status;
    }

    drop();
    forget(entry.inode);
    co_return SystemCallError::kSuccess;
  }

  // A cached copy's grants and length changes wait while the name goes, since each names the file
  // by its record, which is about to stop existing. Its writeback goes on by inode meanwhile.
  std::optional<base::AsyncMutex::Guard> held;
  if (auto cached = findFile(directory.inode, entry.name)) {
    held.emplace(co_await files[*cached]->writeLock.lock());
  }

  Inode orphan = 0;
  if (auto status = co_await format->orphan(*reader, directory.inode, entry.name, orphan);
      status != SystemCallError::kSuccess) {
    co_return status;
  }

  // Looked for again: a caller may have opened the name while the format worked, and then has the
  // file as surely as one that opened it before.
  auto cached = findFile(directory.inode, entry.name);
  drop();
  orphaned(cached, orphan);
  held.reset();
  (void)co_await freeOrphan(cached, entry.name, orphan);
  co_return SystemCallError::kSuccess;
}

void Volume::State::orphaned(std::optional<size_t> cached, Inode orphan) {
  if (!cached) {
    return;
  }

  auto &file = *files[*cached];
  unindexFile(*cached);
  file.inode = orphan;
  file.orphaned = true;
  file.stale = true;
}

base::Async<bool> Volume::State::freeOrphan(std::optional<size_t> cached, const std::string &name,
                                            Inode orphan) {
  if (!cached) {
    if (!co_await format->release(*reader, orphan)) {
      desktop::base::logError("Freeing the removed file %s failed.", name.c_str());
    }
    co_return true;
  }

  // Freed before answering when nothing has the file, as a file closed and then removed usually is,
  // so the caller finds the space back as it would for a file never opened.
  auto &file = *files[*cached];
  if (!file.watching && !file.releasing && !file.released && unreachable(*cached)) {
    file.releasing = true;
    (void)co_await releaseOrphan(*cached);
  } else {
    reapOrphan(*cached);
  }

  co_return true;
}

void Volume::State::fileChannelEnded(size_t index) {
  // A file's record lasts as long as the volume, so the page publishing its length goes with the
  // last channel that could have mapped it, and the next map makes it again.
  auto &file = *files[index];
  if (file.channels) {
    --file.channels;
  }
  if (!file.channels) {
    file.state.release();
    // Nothing reads it now, so what was read ahead of its readers goes.
    dropAhead(file);
  }

  reapOrphan(index);
}

bool Volume::State::attended(const Served<FileService, rpc::File::Server> &served) {
  if (served.server->finished()) {
    return false;
  }
  uint32_t signals = 0;
  return (base::objectSignals(served.server->transport().channel(), &signals) !=
          SystemCallError::kSuccess) ||
         !(signals & kSignalPeerClosed);
}

bool Volume::State::unreachable(size_t index) const {
  for (const auto &served : fileChannels) {
    if ((served.service->index() == index) && attended(served)) {
      return false;
    }
  }

  return unmapped(index);
}

bool Volume::State::unmapped(size_t index) const {
  uint32_t signals = 0;
  return (base::objectSignals(files[index]->pages.handle(), &signals) ==
          SystemCallError::kSuccess) &&
         (signals & kSignalUnused);
}

void Volume::State::reapOrphan(size_t index) {
  auto &file = *files[index];
  if (!file.orphaned || file.watching || file.releasing || file.released) {
    return;
  }

  if (unreachable(index)) {
    file.releasing = true;
    executor.spawn(releaseLater(index));
    return;
  }

  // A channel's end calls this again. Otherwise a mapping or a handle to the pages remains, and the
  // binding fires at once if the last went since the signals were read.
  for (const auto &served : fileChannels) {
    if ((served.service->index() == index) && !served.server->finished()) {
      return;
    }
  }

  file.watching = true;
  executor.spawn(watchOrphan(index));
}

base::Task Volume::State::watchOrphan(size_t index) {
  (void)co_await base::Awaitable(executor, files[index]->pages.handle(), kSignalUnused);
  files[index]->watching = false;
  reapOrphan(index);
}

base::Task Volume::State::releaseLater(size_t index) { (void)co_await releaseOrphan(index); }

base::Async<bool> Volume::State::releaseOrphan(size_t index) {
  auto &file = *files[index];

  // After any writeback or length change under way, which may be using the storage.
  auto held = co_await file.writeLock.lock();

  // Nothing can read the pages again, so what they hold is dropped rather than written: dirty pages
  // go with the pageset, and a failed write's copy with this.
  dropAhead(file);
  file.granted.clear();
  file.pending.clear();

  // A withdrawn volume's storage is not this session's to free; its device has gone.
  auto freed = !active || co_await format->release(*reader, file.inode);
  if (!freed) {
    desktop::base::logError("Freeing a removed file's storage failed.");
  }

  // The last handle, so the pageset and its cached pages go with it.
  (void)base::pagerDetachPageset(pager.handle(), file.pages.handle());
  file.pages = base::Pageset();
  file.released = true;
  file.releasing = false;
  co_return freed;
}

uint64_t Volume::State::now() const {
  uint64_t nanoseconds = 0;
  if (base::clockGet(Clock::kRealtime, &nanoseconds) != SystemCallError::kSuccess) {
    return 0;
  }

  return nanoseconds / 1000000000;
}

base::Async<bool> Volume::State::refresh(Directory &directory) {
  // Cleared first, so a break while the format lists marks the directory again.
  directory.outdated = false;
  std::vector<Entry> entries;
  if (co_await format->list(*reader, directory.inode, entries) != SystemCallError::kSuccess) {
    co_return false;
  }

  // On a volume changed elsewhere, what the new listing changed is reported to the directory's
  // watchers as a change made here would be: a name added, removed, or holding something else.
  if (format->changedElsewhere()) {
    std::unordered_map<std::string_view, const Entry *> before;
    before.reserve(directory.entries.size());
    for (const auto &entry : directory.entries) {
      before.emplace(entry.name, &entry);
    }
    std::vector<std::pair<std::string, ::ChangeKind>> changes;
    for (const auto &entry : entries) {
      auto found = before.find(entry.name);
      if (found == before.end()) {
        changes.emplace_back(entry.name, ::ChangeKind::ADDED);
        continue;
      }
      const auto &was = *found->second;
      if ((was.inode != entry.inode) || (was.size != entry.size) ||
          (was.modified != entry.modified) || (was.kind != entry.kind)) {
        changes.emplace_back(entry.name, ::ChangeKind::CHANGED);
      }
      before.erase(found);
    }
    for (const auto &[name, entry] : before) {
      changes.emplace_back(std::string(name), ::ChangeKind::REMOVED);
    }
    directory.entries = std::move(entries);
    for (const auto &[name, kind] : changes) {
      directory.changes.record(name, kind);
    }
  } else {
    directory.entries = std::move(entries);
  }
  directory.listed = base::MonotonicClock::now();

  // Files learn their attributes from their parent's entry, so files in this directory may have new
  // lengths and first blocks. Not a file whose name was removed, which a new file may have taken.
  // Only the open files are looked up, since a directory may hold thousands of names.
  auto open = filesIn(directory.inode);
  if (open.empty()) {
    co_return true;
  }

  std::unordered_map<std::string_view, const Entry *> named;
  named.reserve(directory.entries.size());
  for (const auto &entry : directory.entries) {
    named.emplace(entry.name, &entry);
  }

  for (auto index : open) {
    auto &file = *files[index];
    auto found = named.find(file.name);
    if (found == named.end()) {
      continue;
    }

    const auto &entry = *found->second;

    // On a volume changed elsewhere, what the listing says of a file holding writes not yet
    // written back is older than what is held here, which wins until it is written; and a file
    // whose length or time changed elsewhere is read afresh.
    if (format->changedElsewhere()) {
      if (file.unwritten()) {
        continue;
      }
      if ((file.size != entry.size) || (file.modified != entry.modified)) {
        forgetPages(file, entry.size);
      }
    }

    if (file.inode != entry.inode) {
      placeFile(index, file.parent, file.name, entry.inode);
    }
    file.size = entry.size;
    file.allocated = entry.allocated;
    file.modified = entry.modified;
    file.readOnly = entry.readOnly;
    file.mode = entry.mode;
    file.state.publish(file.shown, file.size, file.modified, file.allocated);
  }

  co_return true;
}

base::Async<bool> Volume::State::current(Directory &directory) {
  if (!format->changedElsewhere() || directory.stale) {
    co_return true;
  }
  auto now = base::MonotonicClock::now();
  auto age = now - directory.listed;
  if (!directory.outdated && ((age < kListingLifetime) || ((age < kHeldListingLifetime) &&
                                                           format->listingHeld(directory.inode)))) {
    co_return true;
  }
  // Marked now rather than when the listing arrives, so callers meanwhile use what is held rather
  // than each listing the directory again.
  directory.listed = now;
  co_return co_await refresh(directory);
}

base::Task Volume::State::listen(Directory &directory) {
  directory.listening = true;
  while (active && !directory.stale && directory.watchers) {
    auto changed = co_await format->awaitChange(*reader, directory.inode);
    if (!active || directory.stale) {
      break;
    }
    // Ended by unwatched(), which a watch coming again meanwhile carries on from; or the format
    // can no longer say, which a later watch tries again.
    if (!changed) {
      if (std::exchange(directory.quieted, false)) {
        continue;
      }
      break;
    }
    (void)co_await refresh(directory);
  }
  // What the format keeps for waiting goes too, once nothing watches.
  if (active && !directory.stale && !directory.watchers) {
    (void)co_await format->stopAwaiting(*reader, directory.inode);
  }
  directory.listening = false;
  directory.quieted = false;
}

void Volume::State::unwatched(Directory &directory) {
  if (directory.listening && active) {
    directory.quieted = true;
    executor.spawn(stopAwaiting(directory.inode));
  }
}

base::Task Volume::State::stopAwaiting(Inode directory) {
  (void)co_await format->stopAwaiting(*reader, directory);
}

base::Task Volume::State::awaitBreaks() {
  while (active) {
    auto done = co_await format->awaitBreak(*reader);
    if (!done) {
      break;
    }
    executor.spawn(broken(*done));
  }
}

base::Task Volume::State::broken(Format::Break done) {
  std::vector<size_t> open;
  if (active) {
    auto [first, last] = filesByInode.equal_range(done.inode);
    for (auto at = first; at != last; ++at) {
      open.push_back(at->second);
    }
  }

  // What is written here goes to the server before it lets another at the file: the pages, then
  // the length and time they leave owed.
  if (done.writeBack) {
    for (auto index : open) {
      (void)co_await writeBack(index);
    }
    if (!open.empty() && active) {
      (void)co_await format->sync(*reader, done.inode);
    }
  }

  if (done.stale && active) {
    // A file is read afresh, and its directory listed again for its length and time when next used,
    // rather than now, since the change may not have been made yet: the server lets it be once the
    // break is answered. Watchers hear of it from awaitChange() once it is made. Pages holding
    // writes not yet stored win, as they do in refresh().
    std::optional<Inode> parent;
    for (auto index : open) {
      auto &file = *files[index];
      if (file.stale) {
        continue;
      }
      parent = file.parent;
      if (!file.unwritten()) {
        forgetPages(file, file.size);
      }
    }
    for (auto &directory : directories) {
      if (!directory->stale &&
          ((directory->inode == done.inode) || (parent && (directory->inode == *parent)))) {
        directory->outdated = true;
      }
    }
  }

  (void)co_await format->answer(*reader, done);
}

void Volume::State::forgetPages(File &file, uint64_t size) {
  dropAhead(file);
  if (file.extent) {
    (void)base::pagerDiscardPages(pager.handle(), file.pages.handle(), 0,
                                  static_cast<size_t>(file.extent));
  }
  auto wanted = size ? roundUp(size, kPageSize) : kPageSize;
  if (wanted > file.extent) {
    try {
      file.pages.resize(static_cast<size_t>(wanted));
      file.extent = wanted;
    } catch (...) {
      // The pages past the old extent stay out of reach until the file is opened again; what
      // remains reads afresh either way.
    }
  }
}

base::Async<bool> Volume::State::changeEntries(Directory &directory, const std::string *removed,
                                               const Entry *added) {
  if (!format->entriesAsListed()) {
    co_return co_await refresh(directory);
  }

  auto &entries = directory.entries;
  if (removed) {
    std::erase_if(entries, [removed](const Entry &entry) { return entry.name == *removed; });
  }

  if (added) {
    std::erase_if(entries, [added](const Entry &entry) {
      return filesystem::sameName(entry.name, added->name);
    });
    entries.push_back(*added);

    // As refresh() does for every name: an open file under this one learns its attributes.
    for (auto index : filesIn(directory.inode)) {
      auto &file = *files[index];
      if (file.name != added->name) {
        continue;
      }
      if (file.inode != added->inode) {
        placeFile(index, file.parent, file.name, added->inode);
      }
      file.size = added->size;
      file.allocated = added->allocated;
      file.modified = added->modified;
      file.readOnly = added->readOnly;
      file.mode = added->mode;
      file.state.publish(file.shown, file.size, file.modified, file.allocated);
    }
  }

  co_return true;
}

base::Async<Volume::State::Directory *> Volume::State::openDirectory(Inode inode, uint64_t modified,
                                                                     uint16_t mode, bool readOnly,
                                                                     Inode parent,
                                                                     SystemCallError &status) {
  for (auto &directory : directories) {
    if (!directory->stale && (directory->inode == inode)) {
      co_return directory.get();
    }
  }

  auto directory = std::make_unique<Directory>();
  directory->inode = inode;
  directory->modified = modified;
  directory->mode = mode;
  directory->readOnly = readOnly;
  directory->parent = parent;
  status = co_await format->list(*reader, inode, directory->entries);
  if (status != SystemCallError::kSuccess) {
    co_return nullptr;
  }
  directory->listed = base::MonotonicClock::now();

  // Another request may have opened this directory while it was being listed. There must be one
  // record per directory, since a change made through one record would not appear in another's
  // entries or reach its watchers.
  for (auto &existing : directories) {
    if (!existing->stale && (existing->inode == inode)) {
      co_return existing.get();
    }
  }

  directories.push_back(std::move(directory));
  co_return directories.back().get();
}

ChannelHandle Volume::State::serveDirectory(Directory &directory, bool restricted) {
  constexpr size_t kLeastReaped = 64;
  if (directoryChannels.size() >= std::max(kLeastReaped, 2 * directoryChannelsKept)) {
    std::erase_if(directoryChannels, [](const auto &channel) { return channel.over(); });
    directoryChannelsKept = directoryChannels.size();
  }

  auto service = std::make_unique<DirectoryService>(*this, directory, restricted);
  auto pair = base::Channel::create();
  auto channel = pair.second.id();

  auto server =
      std::make_unique<rpc::Directory::Server>(executor, std::move(pair.second), *service);
  server->onEnded([](void *state) { static_cast<DirectoryService *>(state)->end(); },
                  service.get());
  server->start();

  directoryChannels.push_back({std::move(service), std::move(server), channel});
  return pair.first.release();
}

Volume::State::Directory *Volume::State::servedDirectory(uint64_t peer, bool &restricted) {
  for (auto &served : directoryChannels) {
    if (peer && (served.channel == peer) && !served.server->finished()) {
      restricted = served.service->restricted();
      return &served.service->directory();
    }
  }

  return nullptr;
}

Volume::State::Directory *Volume::State::heldDirectory(Inode inode) const {
  for (auto &held : directories) {
    if (!held->stale && (held->inode == inode)) {
      return held.get();
    }
  }

  return nullptr;
}

bool Volume::State::within(const Directory &directory, Inode ancestor) {
  // Bounded by the number held, so a loop in the parents, which should not exist, ends the walk.
  const auto *at = &directory;
  for (size_t steps = 0; steps <= directories.size(); ++steps) {
    if (at->inode == ancestor) {
      return true;
    }
    if (at->inode == format->root()) {
      return false;
    }

    at = heldDirectory(at->parent);
    if (!at) {
      break;
    }
  }

  desktop::base::logError("A held directory's parents do not lead to the root.");
  return true;
}

ChannelHandle Volume::State::serveFile(size_t index, bool restricted, bool readable) {
  constexpr size_t kLeastReaped = 64;
  if (fileChannels.size() >= std::max(kLeastReaped, 2 * fileChannelsKept)) {
    std::erase_if(fileChannels, [](const auto &channel) { return channel.over(); });
    fileChannelsKept = fileChannels.size();
  }
  auto &file = *files[index];
  if (file.stored && !file.channels && unmapped(index)) {
    file.stored = false;
  }
  ++file.channels;

  auto service = std::make_unique<FileService>(*this, index, restricted, readable);
  auto pair = base::Channel::create();
  auto channel = pair.second.id();

  auto server = std::make_unique<rpc::File::Server>(executor, std::move(pair.second), *service);
  server->onEnded([](void *state) { static_cast<FileService *>(state)->end(); }, service.get());
  server->start();

  fileChannels.push_back({std::move(service), std::move(server), channel});
  return pair.first.release();
}

FileService *Volume::State::servedFile(uint64_t peer) {
  for (auto &served : fileChannels) {
    if (peer && (served.channel == peer) && !served.server->finished()) {
      return served.service.get();
    }
  }
  return nullptr;
}

base::Async<SystemCallError> Volume::State::clone(size_t from, size_t into) {
  // Both locks, as for an exchange: the source's writes back what it holds, and the clone's
  // grants go, since what it held does.
  auto first = co_await files[std::min(from, into)]->writeLock.lock();
  auto second = co_await files[std::max(from, into)]->writeLock.lock();

  for (auto index : {from, into}) {
    auto &file = *files[index];
    if (index == into) {
      dropAhead(file);
      for (const auto &run : file.granted) {
        (void)base::pagerRevokeWrites(pager.handle(), file.pages.handle(), run.offset, run.length);
      }
    }
    if (!co_await writeBackLocked(index)) {
      co_return SystemCallError::kNoMemory;
    }
    if (index == into) {
      file.granted.clear();
    }
  }

  Entry cloned;
  if (!co_await format->clone(*reader, placeOf(*files[from]), placeOf(*files[into]), now(),
                              cloned)) {
    co_return SystemCallError::kInvalid;
  }

  auto &file = *files[into];
  file.shown.clear();
  record(file, cloned);
  forgetPages(file, cloned.size);
  if (!file.stale) {
    changed(file.parent, file.name, ::ChangeKind::CHANGED);
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Volume::State::copyRange(State &source, size_t from,
                                                      uint64_t fromOffset, size_t into,
                                                      uint64_t offset, uint64_t length,
                                                      uint64_t &copied) {
  copied = 0;
  auto &reading = *source.files[from];
  auto &file = *files[into];

  // Both files' locks, a volume's before another's and then as for an exchange, or the one file's.
  auto ours = std::pair(this, into);
  auto theirs = std::pair(&source, from);
  auto &one = (theirs < ours) ? reading : file;
  auto &other = (theirs < ours) ? file : reading;
  auto first = co_await one.writeLock.lock();
  std::optional<base::AsyncMutex::Guard> second;
  if (&one != &other) {
    second.emplace(co_await other.writeLock.lock());
  }
  if (!source.active || !active) {
    co_return SystemCallError::kCanceled;
  }

  // What was stored in either is written first, and a store from here on asks for a grant, which
  // waits for the lock.
  dropAhead(file);
  for (const auto &run : file.granted) {
    (void)base::pagerRevokeWrites(pager.handle(), file.pages.handle(), run.offset, run.length);
  }
  if (!co_await writeBackLocked(into) ||
      ((&reading != &file) && !co_await source.writeBackLocked(from))) {
    co_return SystemCallError::kNoMemory;
  }
  file.granted.clear();
  if (fromOffset >= reading.size) {
    co_return SystemCallError::kSuccess;
  }

  Entry updated;
  auto status = co_await format->copyRange(
      *reader, *source.format, placeOf(reading), fromOffset, placeOf(file), offset,
      std::min(length, reading.size - fromOffset), now(), copied, updated);
  if (status != SystemCallError::kSuccess) {
    co_return status;
  }
  record(file, updated);
  forgetPages(file, updated.size);
  if (!file.stale) {
    changed(file.parent, file.name, ::ChangeKind::CHANGED);
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Volume::State::punch(size_t index, uint64_t offset, uint64_t length) {
  auto held = co_await files[index]->writeLock.lock();
  auto &file = *files[index];
  if (file.released) {
    co_return SystemCallError::kNoMemory;
  }

  // Only the file's pages: past its last one there is nothing to free.
  auto end = std::min(offset + length, roundUp(file.size, kPageSize));
  if (offset >= end) {
    co_return SystemCallError::kSuccess;
  }
  dropAhead(file);

  // A program or library something is running keeps its pages, as when shortening it; see
  // resizeLocked.
  base::Vmar fence;
  try {
    fence = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
    fence.map(file.pages, kPageSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
              fence.start());
  } catch (const BusyException &) {
    co_return SystemCallError::kBusy;
  } catch (...) {
    co_return SystemCallError::kNoMemory;
  }

  // A run whose block write failed holds bytes collected from the file, which its retry would put
  // in blocks the hole frees, so it is written first.
  auto overlaps = [&](const File::Pending &run) {
    return (run.offset < end) && (offset < run.offset + run.length);
  };
  if (std::any_of(file.pending.begin(), file.pending.end(), overlaps) &&
      !co_await writeBackLocked(index)) {
    co_return SystemCallError::kNoMemory;
  }

  Entry updated;
  if (!co_await format->punch(*reader, placeOf(file), offset, end - offset, now(), updated)) {
    co_return SystemCallError::kUnexpected;
  }
  record(file, updated);

  // The format no longer has blocks or reservations for the range, so its grants go: a clean page
  // would otherwise be written without asking, and none would collect it. Dirty pages keep theirs
  // until discarded with the rest. Nothing collects meanwhile, since this holds the write lock, so
  // a store that races the call lands in a page about to be dropped, or asks after it.
  (void)base::pagerRevokeWrites(pager.handle(), file.pages.handle(), offset, end - offset);
  file.granted.drop(offset, end);

  // The pages read the hole next time, as zeroes.
  base::pagerDiscardPages(pager.handle(), file.pages.handle(), offset, end - offset);
  co_return SystemCallError::kSuccess;
}

size_t Volume::State::openOrphan(const Entry &entry) {
  auto file = std::make_unique<File>(executor, unwritten);
  file->index = files.size();
  file->inode = entry.inode;
  file->size = entry.size;
  file->allocated = entry.allocated;
  file->modified = entry.modified;
  file->mode = entry.mode;
  file->orphaned = true;
  file->stale = true;
  file->extent = entry.size ? roundUp(entry.size, kPageSize) : kPageSize;
  file->pages = pager.createPageset(files.size(), file->extent);
  files.push_back(std::move(file));
  return files.size() - 1;
}

base::Async<SystemCallError> Volume::State::exchange(size_t one, size_t other) {
  // Each file's lock, the lower index first, so two exchanges of the same pair cannot each hold
  // one: no writeback, allocation or length change goes on while their contents swap.
  auto first = co_await files[std::min(one, other)]->writeLock.lock();
  auto second = co_await files[std::max(one, other)]->writeLock.lock();

  for (auto index : {one, other}) {
    auto &file = *files[index];
    dropAhead(file);

    // A granted clean page is written without asking, and its store would then land in pages about
    // to be dropped. Withdrawn first, so a store after this asks, and waits for the lock.
    for (const auto &run : file.granted) {
      (void)base::pagerRevokeWrites(pager.handle(), file.pages.handle(), run.offset, run.length);
    }
    if (!co_await writeBackLocked(index)) {
      co_return SystemCallError::kNoMemory;
    }
    file.granted.clear();
  }

  Entry ones;
  Entry others;
  if (!co_await format->exchange(*reader, placeOf(*files[one]), placeOf(*files[other]), ones,
                                 others)) {
    co_return SystemCallError::kUnexpected;
  }

  // Read afresh, as for a file something else changed.
  for (auto [index, updated] : {std::pair{one, &ones}, std::pair{other, &others}}) {
    auto &file = *files[index];
    file.shown.clear();
    record(file, *updated);
    forgetPages(file, updated->size);
    if (!file.stale) {
      changed(file.parent, file.name, ::ChangeKind::CHANGED);
    }
  }
  co_return SystemCallError::kSuccess;
}

base::Task Volume::State::serve() {
  while (active) {
    PortPacket packets[8];
    size_t count = sizeof(packets) / sizeof(packets[0]);

    auto status = base::portWait(port.handle(), packets, &count, 0);
    if (status == SystemCallError::kTimedOut) {
      // Waits for the port to have packets again; the loop above takes them.
      co_await base::Awaitable(executor, port.handle());
      continue;
    }

    if (status != SystemCallError::kSuccess) {
      co_return;
    }

    for (size_t index = 0; index < count; ++index) {
      const auto &packet = packets[index];
      if ((packet.type != PortPacket::Type::kPager) ||
          ((packet.pager.command != PagerCommand::kRead) &&
           (packet.pager.command != PagerCommand::kWrite))) {
        continue;
      }

      // Spawned rather than awaited, so a request waiting on a disk read does not delay the next.
      // Each request claimed its own pages, so two fills never touch the same page.
      auto key = static_cast<size_t>(packet.key);
      if (packet.pager.command == PagerCommand::kWrite) {
        executor.spawn(permit(key, packet.pager.offset, packet.pager.length));
      } else {
        executor.spawn(fill(key, packet.pager.offset, packet.pager.length, packet.pager.fault));
      }
    }
  }
}

base::Task Volume::State::fill(size_t index, uint64_t offset, uint64_t length, uint64_t fault) {
  // The cost of a page fault on a mapped file, from pager request to pages supplied. Block and
  // pager trace categories show the work underneath.
  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kFs, "fill");
  base::traceCounter(desktop::TraceCategory::kFs, "fillBytes", length);

  auto &file = *files[index];
  if (!active || file.released) {
    co_return;
  }

  // A reader going through the file in order is given what was read ahead of it.
  if (co_await fillAhead(file, offset, length)) {
    co_return;
  }
  if (!active || file.released) {
    co_return;
  }

  // A buffer from this volume, filled and then given to the kernel as the file's pages. From a
  // separate pool from the format's reads, since filling asks the format where the bytes are, and
  // that read must not wait for a buffer this fill holds.
  auto scratch = co_await reader->claim();
  auto read =
      scratch && active && co_await readBytes(file, offset, length, scratch.data(), &scratch);
  auto ok = read && supplyPages(file, offset, scratch.pages(), 0, length);
  if (ok && active) {
    noted(file, offset, length);
    co_return;
  }

  // One block the device cannot read, or whose contents do not match its check, fails the whole
  // read, so the pages around it are read alone: only what cannot be read fails, and the reader is
  // given the rest of the file. Only from the page the request is for up to the first that fails,
  // since a device that has stopped answering can take seconds to fail each read; the rest of the
  // run is given up, for whoever needs it to ask for again.
  //
  // Not for a format that moves its bytes itself: what fails there is the server rather than a
  // block of it, and each further read would wait for it again.
  auto end = offset + length;
  auto failed = offset;
  auto failing = length;
  if (scratch && active && !format->movesBytes() && (length > kPageSize)) {
    failed = co_await salvage(file, fault, end, scratch);
    failing = kPageSize;
  }

  if (!active) {
    base::pagerFailPages(pager.handle(), file.pages.handle(), offset, length,
                         SystemCallError::kCanceled);
    co_return;
  }

  // Told to those waiting now; the next access asks again (pagerFailPages).
  if (failed < end) {
    desktop::base::logError(
        "%s %llu bytes at %llu of a file failed.", read ? "Supplying" : "Reading",
        static_cast<unsigned long long>(failing), static_cast<unsigned long long>(failed));
    base::pagerFailPages(pager.handle(), file.pages.handle(), failed, failing,
                         SystemCallError::kUnexpected);
  }
  base::pagerReleasePages(pager.handle(), file.pages.handle(), offset, length);
}

base::Async<uint64_t> Volume::State::salvage(File &file, uint64_t fault, uint64_t end,
                                             const Held &scratch) {
  for (auto at = fault; at < end; at += kPageSize) {
    if (!active || !co_await readBytes(file, at, kPageSize, scratch.data(), &scratch) ||
        !supplyPages(file, at, scratch.pages(), 0, kPageSize)) {
      co_return at;
    }
  }
  co_return end;
}

std::vector<Volume::State::File::Unsent> Volume::State::File::unsent(uint64_t offset,
                                                                     uint64_t length) const {
  std::vector<Unsent> found;
  auto add = [&](uint64_t from, uint64_t size, uint64_t dirty, const uint8_t *bytes) {
    for (uint64_t page = 0; page < size / kPageSize; ++page) {
      auto at = from + page * kPageSize;
      if ((dirty & (uint64_t{1} << page)) && (at >= offset) && (at < offset + length)) {
        const auto *start = bytes + page * kPageSize;
        found.push_back({at - offset, {start, start + kPageSize}});
      }
    }
  };
  for (const auto &run : pending) {
    add(run.offset, run.length, run.dirty, run.bytes.data());
  }
  for (const auto &run : sending) {
    add(run.offset, run.length, run.dirty, *run.bytes);
  }
  return found;
}

base::Async<bool> Volume::State::readBytes(File &file, uint64_t offset, uint64_t length,
                                           uint8_t *into, const Held *device) {
  // A page may leave memory once it is collected, which is before the volume has it, so what was
  // collected and may not be there yet goes over what the volume gives. A page collected while this
  // reads was written since this began, and may be gone too when this supplies it: all is then read
  // again.
  auto reading = file.readings.insert(file.readings.end(), {offset, length});
  auto ok = false;
  do {
    reading->overtaken = false;
    auto unsent = file.unsent(offset, length);
    ok = co_await readStored(file, offset, length, into, device);
    for (const auto &page : unsent) {
      memcpy(into + page.at, page.bytes.data(), kPageSize);
    }
  } while (reading->overtaken && active && !file.released);
  file.readings.erase(reading);

  // Zero the tail, since the last block read contains whatever the volume holds after the file's
  // last byte.
  if (ok && (file.size > offset)) {
    auto tail = file.size - offset;
    if (tail < length) {
      memset(into + tail, 0, length - tail);
    }
  }
  co_return ok;
}

base::Async<bool> Volume::State::readStored(File &file, uint64_t offset, uint64_t length,
                                            uint8_t *into, const Held *device) {
  // What the reads below do not cover reads as zero: holes, short files, and the slack at the end
  // of the last cluster. map() promises bytes past the file's length read as zero, and volumes do
  // not clear slack.
  //
  // A file whose bytes are not stored in their final form, or a format that moves bytes itself.
  // There is no location to ask for, so the format produces them into the buffer, which is why
  // this is a separate entry point. See services/files.md.
  auto ok = true;
  if (file.compressed || format->movesBytes()) {
    memset(into, 0, length);
    ok = co_await format->fetch(*reader, file.inode, offset, length, into);
  } else if (!device) {
    ok = false;
  } else {
    // Where each run of the range lies, then all of them in one read: a fragmented file's runs
    // would otherwise each be a round trip to the driver, one after another.
    auto blockSize = reader->blockSize();
    std::vector<Reader::Segment> segments;
    for (uint64_t done = 0; done < length;) {
      auto at = offset + done;
      if (at >= file.size) {
        break;
      }

      auto where = co_await format->extent(*reader, file.inode, at);
      if (!where.length) {
        break;
      }

      auto want = length - done;
      if (where.length < want) {
        want = where.length;
      }

      // Whole blocks, since that is what the device transfers; the run started on a page
      // boundary and so on a block boundary.
      auto blocks = static_cast<uint32_t>(want / blockSize);
      if (!blocks) {
        ok = false;
        break;
      }

      // A hole: the format names no block. The bytes are zero and already zeroed in the buffer, so
      // skip it.
      //
      // Skip rather than stop: data can follow a hole in a sparse file, and stopping would deliver
      // the rest of the run as zeroes.
      if (where.block) {
        segments.push_back({where.block, blocks, done, where.key});
      }
      done += uint64_t{blocks} * blockSize;
    }

    // Only what no segment covers is zeroed. The buffer's pages are usually new, since supplying
    // the last read's moved them out, so touching the rest would only make this process take them
    // and zero them again before the device's bytes replaced them.
    uint64_t covered = 0;
    for (const auto &segment : segments) {
      if (segment.offset > covered) {
        memset(into + covered, 0, segment.offset - covered);
      }
      covered = segment.offset + uint64_t{segment.count} * blockSize;
    }
    if (length > covered) {
      memset(into + covered, 0, length - covered);
    }

    ok = ok && (segments.empty() || co_await reader->readSegments(segments, *device));

    // Before the bytes reach anyone: a format that records what its blocks hold checks them.
    ok = ok && (segments.empty() ||
                co_await format->checkRead(*reader, file.inode, offset, segments, into));
  }

  co_return ok;
}

namespace {
// Waits for a chunk read ahead to have been fetched, however that went.
template <typename Chunk> struct Fetched {
  Chunk &chunk;
  bool await_ready() const { return chunk.done; }
  void await_suspend(std::coroutine_handle<> waiter) { chunk.waiting.push_back(waiter); }
  void await_resume() const {}
};
} // namespace

uint64_t Volume::State::aheadWindow(const File &file) const {
  // A file being written is not read ahead: what is read would not hold what is written.
  if (file.unwritten()) {
    return 0;
  }
  return format->readAhead(file.inode);
}

base::Async<bool> Volume::State::fillAhead(File &file, uint64_t offset, uint64_t length) {
  auto window = aheadWindow(file);
  if (!window) {
    dropAhead(file);
    co_return false;
  }

  // The reader whose read-ahead reaches the fault takes the chunks up to the one holding it, and
  // beyond while its run goes on, so that no other fault takes them, and is read further ahead.
  auto end = offset + length;
  std::vector<std::shared_ptr<Chunk>> taken;
  for (auto &stream : file.streams) {
    if (stream.chunks.empty() || (offset < stream.next) || (offset >= stream.fetched)) {
      continue;
    }
    // A reader that skipped a whole chunk strides through the file, as one reading where each of a
    // film's clusters begins does, rather than reading it: read ahead of, it would be given the
    // whole file for a page a stride. It is followed again from past the fault, and read ahead
    // once its faults come in order again; what was read ahead of it beyond the fault goes.
    auto strides = offset >= stream.chunks.front()->offset + stream.chunks.front()->length;
    while (!stream.chunks.empty() && (stream.next < end)) {
      taken.push_back(std::move(stream.chunks.front()));
      stream.chunks.pop_front();
      stream.next = taken.back()->offset + taken.back()->length;
    }
    stream.used = ++file.streamUses;
    if (strides) {
      stream.chunks.clear();
      stream.fetched = stream.next;
      stream.window = 0;
    } else {
      stream.window = std::min(window, stream.window * 2);
      readAhead(file, stream);
    }
    break;
  }
  if (taken.empty()) {
    co_return false;
  }

  // Each chunk is given whole, the pages before the fault too, since the reader skipped them and
  // may come back. One read after its pages were dropped, or that could not be read, is not: the
  // fault is then filled the ordinary way.
  auto drops = file.aheadDrops;
  for (const auto &chunk : taken) {
    co_await Fetched<Chunk>{*chunk};
    if (!active || file.released || (file.aheadDrops != drops)) {
      co_return false;
    }
    if (!chunk->ok || !supplyPages(file, chunk->offset, chunk->pages, 0, chunk->length)) {
      dropAhead(file);
      co_return false;
    }
  }
  co_return taken.back()->offset + taken.back()->length >= end;
}

void Volume::State::noted(File &file, uint64_t offset, uint64_t length) {
  auto window = aheadWindow(file);
  if (!window) {
    return;
  }

  // The second fault in order: the reader is read ahead from here on.
  auto end = offset + length;
  for (auto &stream : file.streams) {
    if (!stream.chunks.empty() || (stream.next != offset)) {
      continue;
    }
    stream.next = end;
    stream.used = ++file.streamUses;
    stream.window = std::max(stream.window, std::min(window, kFirstWindow));
    readAhead(file, stream);
    return;
  }

  // A fault where no reader was expected, perhaps a new reader's first, followed in place of the
  // reader least recently heard from.
  if (file.streams.size() >= kStreams) {
    file.streams.erase(std::min_element(
        file.streams.begin(), file.streams.end(),
        [](const Stream &one, const Stream &other) { return one.used < other.used; }));
  }
  file.streams.push_back(Stream{.next = end, .used = ++file.streamUses});
}

void Volume::State::readAhead(File &file, Stream &stream) {
  auto end = roundUp(file.size, kPageSize);
  stream.fetched = std::max(stream.fetched, stream.next);
  while ((stream.fetched < end) && (stream.fetched < stream.next + stream.window) &&
         (*aheadHeld + kAheadChunk <= kAheadMemory)) {
    auto chunk = std::make_shared<Chunk>();
    chunk->offset = stream.fetched;
    chunk->length = std::min(kAheadChunk, end - stream.fetched);
    try {
      chunk->pages = base::Pageset::create(chunk->length);
      chunk->pages.alloc(0, chunk->length);
      chunk->reservation = base::Vmar::reserve(kCurrentAddressSpace, chunk->length);
      chunk->at = reinterpret_cast<uint8_t *>(
          chunk->reservation.map(chunk->pages, chunk->length, MemoryPermissions::kReadWrite,
                                 MemoryCache::kWriteBack, 0, chunk->reservation.start()));
    } catch (const std::exception &) {
      // The reader goes on as far as it is read ahead, and is filled the ordinary way past that.
      break;
    }
    chunk->held = aheadHeld;
    *aheadHeld += chunk->length;
    stream.fetched += chunk->length;
    stream.chunks.push_back(chunk);
    executor.spawn(fetchAhead(file.index, std::move(chunk)));
  }
}

base::Task Volume::State::fetchAhead(size_t index, std::shared_ptr<Chunk> chunk) {
  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kFs, "fetch ahead");
  auto &file = *files[index];
  auto ok = active && !file.released;
  if (ok && (file.compressed || format->movesBytes())) {
    // Produced by the format into the chunk itself.
    ok = co_await readBytes(file, chunk->offset, chunk->length, chunk->at, nullptr);
  } else {
    // Read by the device into one of the volume's buffers at a time, which only the device's own
    // buffers can be, and copied into the chunk.
    for (uint64_t done = 0; ok && (done < chunk->length);) {
      auto scratch = co_await reader->claim();
      ok = scratch && active && !file.released;
      auto piece = std::min<uint64_t>(reader->claimSize(), chunk->length - done);
      ok = ok && co_await readBytes(file, chunk->offset + done, piece, scratch.data(), &scratch);
      if (ok) {
        memcpy(chunk->at + done, scratch.data(), piece);
      }
      done += piece;
    }
  }
  chunk->ok = ok;
  chunk->done = true;
  for (auto waiter : std::exchange(chunk->waiting, {})) {
    executor.ready(waiter);
  }
}

void Volume::State::dropAhead(File &file) {
  // A fault waiting for a chunk it took sees this and leaves the chunk be.
  ++file.aheadDrops;
  file.streams.clear();
}

void Volume::State::prefetch(size_t index, uint64_t offset, uint64_t length) {
  auto &file = *files[index];
  if (!active || file.released || file.prefetched || !aheadWindow(file) || (offset >= file.size)) {
    return;
  }
  file.prefetched = true;

  // Whole pages, inside the file.
  auto job = std::make_shared<Prefetch>();
  job->index = index;
  job->next = roundDown(offset, kPageSize);
  job->end = roundUp(std::min(length, file.size - offset) + offset, kPageSize);
  for (size_t worker = 0; worker < kPrefetchWorkers; ++worker) {
    executor.spawn(prefetchPieces(job));
  }
}

base::Task Volume::State::prefetchPieces(std::shared_ptr<Prefetch> job) {
  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kFs, "prefetch");
  while (job->next < job->end) {
    // Each piece starts only when the volume has nothing else to do, so the fills faults are
    // waiting for go first, and the prefetch takes the time the volume spends waiting for the
    // device.
    co_await executor.idle();

    // Stops once the file is written, gone, or the volume is: what is read would not hold what is
    // written.
    auto *file = files[job->index].get();
    if (!active || file->released || !aheadWindow(*file)) {
      co_return;
    }

    auto scratch = co_await reader->claimBackground();
    file = files[job->index].get();
    if (!scratch || !active || file->released) {
      co_return;
    }

    // The next piece, taken once there is a buffer to read it into, as much as the buffer holds.
    if (job->next >= job->end) {
      co_return;
    }
    auto at = job->next;
    auto piece = std::min<uint64_t>(scratch.size(), job->end - at);
    job->next += piece;

    auto drops = file->aheadDrops;
    if (!co_await readBytes(*file, at, piece, scratch.data(), &scratch)) {
      co_return;
    }

    // Supplying moves and unmaps a buffer's worth of pages, which waits for idle time too. Pages a
    // fault has had meanwhile are present already, and the kernel leaves them. One written
    // meanwhile may be gone again, so nothing is supplied once the file has been.
    co_await executor.idle();
    file = files[job->index].get();
    if (!active || file->released || (file->aheadDrops != drops) ||
        !supplyPages(*file, at, scratch.pages(), 0, piece)) {
      co_return;
    }
  }
}

bool Volume::State::supplyPages(File &file, uint64_t offset, const base::PagesetRef &from,
                                uint64_t at, uint64_t length) {
  return base::pagerSupplyPages(pager.handle(), file.pages.handle(), offset, from.handle(), at,
                                length) == SystemCallError::kSuccess;
}

base::Task Volume::State::permit(size_t index, uint64_t offset, uint64_t length) {
  auto &file = *files[index];
  auto entered = co_await enter(index, length);
  auto held = co_await file.writeLock.lock();
  if (file.released) {
    co_return;
  }

  auto allowed = false;

  // Only the part of the request inside the file. The kernel extends a request from the faulting
  // page over every present page after it, which after a truncation includes pages past the end
  // that have no blocks. Granting one would let a later write, once the file grew over it, store
  // into a page that writeback has nowhere to put.
  auto inside = std::min(offset + length, roundUp(file.size, kPageSize));
  auto granted = (inside > offset) ? inside - offset : 0;

  // Allocate space for the data before the write is allowed. A full volume is reported here,
  // failing the write at the instruction that made it, rather than losing the file's last page
  // later.
  if (active && !readOnly && !file.readOnly && granted && !entered.refused()) {
    allowed = co_await allocateUngranted(index, offset, granted);
  }

  if (!allowed) {
    auto refusal = !active                     ? SystemCallError::kCanceled
                   : readOnly || file.readOnly ? SystemCallError::kAccessDenied
                   : !granted                  ? SystemCallError::kOutOfBounds
                   : entered.refused()         ? SystemCallError::kUnexpected
                                               : SystemCallError::kNoMemory;

    // Past the end is what a write() racing another description's shortening of the file runs into,
    // and the writer allocates again (services/files.md#writes-and-durability), so it is not worth
    // a line each time. A store through a mapping past the end faults, which is reported.
    if (refusal != SystemCallError::kOutOfBounds) {
      desktop::base::logWarning("Writing %llu bytes at %llu of a file was refused.",
                                static_cast<unsigned long long>(length),
                                static_cast<unsigned long long>(offset));
    }
    base::pagerRefuseWrites(pager.handle(), file.pages.handle(), offset, length, refusal);
    co_return;
  }

  // The rest goes back unwritable, to fault again if the file grows over it. Only the first page
  // has a writer waiting, and it is inside the file.
  if (granted < length) {
    base::pagerRefuseWrites(pager.handle(), file.pages.handle(), offset + granted, length - granted,
                            SystemCallError::kOutOfBounds);
    length = granted;
  }

  file.stored = true;
  allowWrites(file, offset, length);

  // A fault is a store, dated even when the run was allocated already and the format had nothing to
  // do. After the writer is let go, since a format may write a record to date it.
  (void)co_await date(file);
  co_return;
}

base::Async<bool> Volume::State::allocateUngranted(size_t index, uint64_t offset, uint64_t length,
                                                   uint64_t granting) {
  auto &file = *files[index];
  for (auto attempt = 0;; ++attempt) {
    auto missing = file.granted.missing(offset, length);

    auto allocated = true;
    auto time = now();
    for (const auto &run : missing) {
      Entry updated;
      if (!co_await format->allocate(*reader, placeOf(file), run.offset, run.length, time,
                                     updated)) {
        allocated = false;
        break;
      }

      record(file, updated);
      file.datedAt = time;

      // Recorded before the kernel is told, so a flush racing the new writer finds it. Collecting
      // a clean page only costs checking its slot.
      //
      // What was read ahead of the file's readers would not hold what is written, and nothing more
      // is read ahead while there is a grant (aheadWindow).
      if (run.offset < granting) {
        file.granted.add({run.offset, std::min(run.length, granting - run.offset)});
        dropAhead(file);
      }
    }

    if (allocated) {
      break;
    }

    // Writing the file back settles what its earlier writes replaced, which the format can then
    // free. Only once, and only if there is something to write.
    if (attempt || (file.granted.empty() && file.pending.empty()) ||
        !co_await writeBackLocked(index)) {
      co_return false;
    }
  }

  startFlushing();
  co_return true;
}

void Volume::State::measure() {
  auto time = base::MonotonicClock::now();
  if ((measured != base::MonotonicClock::time_point{}) && (time - measured < kLimitsLast)) {
    return;
  }
  measured = time;

  // What could hold files, which what programs hold leaves, so the limits fall as memory fills.
  SystemMemoryInfo memory = {};
  if (base::systemMemoryInfo(&memory) != SystemCallError::kSuccess) {
    return;
  }
  limits =
      filesystem::UnwrittenLimits::of((memory.availablePages + memory.dirtyPages) * memory.pageSize,
                                      memory.pressure == MemoryPressure::kCritical);
  dirtyEverywhere = memory.dirtyPages * memory.pageSize;
}

base::Async<Volume::State::Entering> Volume::State::enter(size_t index, uint64_t length) {
  auto bytes = std::min(length, kAtOnce);
  auto held = [this] { return unwritten + entering; };
  if (held() + bytes <= filesystem::UnwrittenLimits::kAlways) {
    co_return Entering(entering, bytes);
  }

  // A volume read-only or gone answers the writer without its waiting.
  for (auto waited = false; active && !readOnly; waited = true) {
    measure();
    auto full = limits.full(held(), dirtyEverywhere);
    if (full && waited && stuck) {
      co_return Entering();
    }

    // Holding no more than is written down to, the volume has nothing to wait for: what fills it
    // is entering.
    if (unwritten <= limits.goal(dirtyEverywhere)) {
      break;
    }
    if (limits.starts(held(), dirtyEverywhere)) {
      startDraining();
    }
    if (!full) {
      break;
    }
    co_await drained;
  }

  Entering entered(entering, bytes);
  if (active && (files[index]->granted.bytes() >= kLittle)) {
    auto time = std::chrono::duration_cast<std::chrono::microseconds>(
        base::MonotonicClock::now().time_since_epoch());
    if (auto wait = pace.wait(static_cast<uint64_t>(time.count()), bytes, held(), limits)) {
      auto timer = base::TimerRef::create();
      timer.setAfter(std::chrono::microseconds(wait));
      (void)co_await base::Awaitable(executor, timer.handle());
    }
  }
  co_return entered;
}

void Volume::State::startDraining() {
  if (!draining) {
    draining = true;
    stuck = false;
    executor.spawn(drain());
  }
}

base::Task Volume::State::drain() {
  while (active) {
    measure();
    auto goal = limits.goal(dirtyEverywhere);
    if (unwritten <= goal) {
      break;
    }

    // Those holding the most first, which frees the most for each file written.
    std::vector<std::pair<uint64_t, size_t>> holding;
    for (const auto &file : files) {
      if (!file->granted.empty()) {
        holding.emplace_back(file->granted.bytes(), file->index);
      }
    }
    std::sort(holding.begin(), holding.end(), std::greater<>());

    auto wrote = false;
    for (const auto &[bytes, index] : holding) {
      if (!active || (unwritten <= goal)) {
        break;
      }
      wrote = co_await writeBack(index, unwritten - goal, true) || wrote;
    }

    // What failed stays held, and is tried again when a writer next comes or the timer fires.
    if (!wrote) {
      stuck = true;
      break;
    }
  }
  draining = false;
  drained.notify();
}

base::Async<bool> Volume::State::date(File &file) {
  auto time = now();
  if (!time || (time == file.datedAt)) {
    file.dated = true;
    co_return true;
  }

  Entry updated;
  if (co_await format->setModified(*reader, placeOf(file), time, updated) !=
      SystemCallError::kSuccess) {
    co_return false;
  }

  record(file, updated);
  file.datedAt = time;
  startFlushing();
  co_return true;
}

base::Async<SystemCallError> Volume::State::prepare(size_t index, Range &range) {
  auto &file = *files[index];
  auto &offset = range.offset;
  auto length = range.length;
  const auto *holder = range.holder;
  auto *reports = range.reports;

  // Only a store dirties anything.
  Entering entered;
  if (holder) {
    entered = co_await enter(index, length);
    if (entered.refused()) {
      co_return SystemCallError::kUnexpected;
    }
  }

  auto held = co_await file.writeLock.lock();
  if (!active || file.released) {
    co_return SystemCallError::kCanceled;
  }

  // An append's range starts where the file ends under the write lock, which every change to the
  // length holds, so two appends are given ranges one after the other.
  if (range.append) {
    offset = file.size;
    if (offset + length < offset) {
      co_return SystemCallError::kInvalid;
    }
  }

  auto before = file.size;
  auto end = offset + length;

  // Growth past what the volume has free is refused before anything is allocated. Allocating it
  // would take every free block before failing, which can leave too little to shorten the file
  // again. Only for large growth, since desktopfs counts its free space by walking every changed
  // file; a small range runs out at most a little way past the free space. Holes inside the old
  // length are not counted, so this refuses only what certainly cannot fit.
  //
  // What was freed since the last commit is not free until a commit releases it, which allocation
  // makes when it runs short. So growth that does not fit commits and is measured again, rather
  // than being refused space that allocating it would have found.
  //
  // A format that moves bytes itself sets nothing aside, and answers for its space by asking a
  // server, so it is asked only for growth that says something of what is to come, as setting a
  // length or posix_fallocate() may.
  constexpr uint64_t kCheckedGrowth = 1024 * 1024;
  constexpr uint64_t kCheckedElsewhere = 64 * kCheckedGrowth;
  if ((end > before) && (end - std::max(offset, before) >=
                         (format->movesBytes() ? kCheckedElsewhere : kCheckedGrowth))) {
    auto growth = end - std::max(offset, before);
    Space space;
    auto tooLarge = co_await format->space(*reader, space) && space.blockSize &&
                    (growth / space.blockSize > space.freeBlocks);
    if (tooLarge && co_await format->commit(*reader)) {
      tooLarge = co_await format->space(*reader, space) && space.blockSize &&
                 (growth / space.blockSize > space.freeBlocks);
    }
    if (tooLarge) {
      co_return SystemCallError::kNoMemory;
    }
  }

  // Held before the length grows, so the growth is never shown before the store fills it, and
  // published at once: the pending count tells a description that the length may be behind.
  range.generation = (holder && reports && (end > file.shown.of(file.size))) ? reports->next() : 0;
  range.holding = holder && file.shown.hold(offset, end, holder, file.size,
                                            reports ? reports->word() : nullptr, range.generation);
  if (range.holding) {
    file.state.publish(file.shown, file.size, file.modified, file.allocated);
  } else {
    range.generation = 0;
  }
  auto unhold = [&] {
    if (range.holding) {
      (void)file.shown.confirm(offset, end, holder);
      file.state.publish(file.shown, file.size, file.modified, file.allocated);
      range.holding = false;
      range.generation = 0;
    }
  };

  if (end > file.size) {
    if (auto status = co_await resizeLocked(index, end); status != SystemCallError::kSuccess) {
      unhold();
      co_return status;
    }
  }

  if (!length) {
    co_return SystemCallError::kSuccess;
  }

  // Whole pages, since that is what a grant covers. The file now reaches the end of the range, so
  // the last page is inside it.
  //
  // All of the range is allocated, so a full volume refuses the write before any of it is stored,
  // and no more of it granted than may be stored at once. Nothing is granted for posix_fallocate:
  // a store asks, and has what was allocated.
  auto from = roundDown(offset, kPageSize);
  auto to = roundUp(end, kPageSize);
  auto granting = holder ? std::min(to, from + kAtOnce) : from;
  if (!co_await allocateUngranted(index, from, to - from, granting)) {
    desktop::base::logWarning("Writing %llu bytes at %llu of a file was refused.",
                              static_cast<unsigned long long>(length),
                              static_cast<unsigned long long>(offset));

    // Nothing is written, so the file keeps the length it had. Blocks allocated before the one that
    // failed stay with the file and its grants, as a refused fault leaves them.
    unhold();
    if ((file.size != before) &&
        (co_await resizeLocked(index, before) != SystemCallError::kSuccess)) {
      desktop::base::logError("Restoring a file's length after a refused write failed.");
    }
    co_return SystemCallError::kNoMemory;
  }
  if (!holder) {
    co_return SystemCallError::kSuccess;
  }

  // Whole pages past the old end hold nothing yet.
  range.past = before;
  range.rest = (granting < end) ? end - granting : 0;
  co_await supplyZeroes(file, std::max(from, roundUp(before, kPageSize)), granting);
  allowWrites(file, from, granting - from);

  // A write is dated here, whether or not it needed space, since stores into granted pages never
  // ask. Only a store, which is what a holder means: posix_fallocate changes no bytes.
  (void)co_await date(file);
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Volume::State::prepareMore(size_t index, Range &range) {
  auto &file = *files[index];
  auto entered = co_await enter(index, range.length);
  if (entered.refused()) {
    co_return SystemCallError::kUnexpected;
  }

  auto held = co_await file.writeLock.lock();
  if (!active || file.released) {
    co_return SystemCallError::kCanceled;
  }

  auto end = range.offset + range.length;
  if (end > file.size) {
    co_return SystemCallError::kOutOfBounds;
  }

  auto from = roundDown(range.offset, kPageSize);
  auto granting = std::min(roundUp(end, kPageSize), from + kAtOnce);
  if (!co_await allocateUngranted(index, from, granting - from)) {
    co_return SystemCallError::kNoMemory;
  }

  // Only pages the store fills whole. Since prepare() another writer may have put something past
  // the range's end, in its last page, and that may be on the volume and no longer in memory.
  range.rest = (granting < end) ? end - granting : 0;
  co_await supplyZeroes(file, roundUp(std::max(range.offset, range.past), kPageSize),
                        std::min(granting, roundDown(end, kPageSize)));
  allowWrites(file, from, granting - from);
  (void)co_await date(file);
  co_return SystemCallError::kSuccess;
}

base::Async<bool> Volume::State::supplyZeroes(File &file, uint64_t from, uint64_t to) {
  if (from >= to) {
    co_return true;
  }
  auto scratch = co_await reader->claim();
  for (auto at = from; scratch && (at < to);) {
    auto run = std::min<uint64_t>(to - at, reader->claimSize());
    memset(scratch.data(), 0, run);
    if (!supplyPages(file, at, scratch.pages(), 0, run)) {
      co_return false;
    }
    at += run;
  }
  co_return static_cast<bool>(scratch);
}

void Volume::State::allowWrites(File &file, uint64_t offset, uint64_t length) {
  // Cached pages become writable now, and their stores never ask. Pages that are not cached are
  // skipped and fault in as usual; the run recorded lets their write requests through without
  // allocating again.
  if (base::pagerAllowWrites(pager.handle(), file.pages.handle(), offset, length) !=
      SystemCallError::kSuccess) {
    desktop::base::logError("Allowing a write of %llu bytes at %llu failed.",
                            static_cast<unsigned long long>(length),
                            static_cast<unsigned long long>(offset));
  }
}

void Volume::State::startFlushing() {
  if (!flushing) {
    flushing = true;
    executor.spawn(flusher());
  }
}

uint64_t Volume::State::pieceSize() const {
  return std::max(kAtOnce, uint64_t{format->storesAtOnce()} * reader->claimSize());
}

base::Async<bool> Volume::State::writeBack(size_t index, uint64_t most, bool withdraw) {
  auto &file = *files[index];

  // As flush and the writeback timer find them, so what a writer reported stored is shown at the
  // latest when its file is next written back, and its directory's watchers are told.
  settle(file);
  auto pass = co_await file.passing.lock();

  // What the file holds now is at the front of its runs, and what writers add meanwhile goes behind
  // it, so this ends however fast they write.
  auto ok = true;
  auto wrote = false;
  uint64_t left = 0;
  for (auto first = true; first || (ok && left); first = false) {
    auto held = co_await file.writeLock.lock();
    if (first) {
      if (!file.unwritten()) {
        co_return active;
      }
      left = std::min(most, file.granted.bytes());
      file.datedBefore = file.dated;
      file.dated = false;
    }
    auto piece = std::min(left, pieceSize());
    ok = co_await writePiece(file, piece, withdraw, wrote);
    left -= piece;
    if (!ok || !left) {
      wroteBack(file, wrote);
    }
  }
  co_return ok;
}

base::Async<bool> Volume::State::writeBackLocked(size_t index) {
  auto &file = *files[index];
  if (!file.unwritten()) {
    co_return active;
  }

  file.datedBefore = file.datedBefore || file.dated;
  file.dated = false;
  auto ok = true;
  auto wrote = false;
  auto left = file.granted.bytes();
  do {
    auto piece = std::min(left, pieceSize());
    ok = co_await writePiece(file, piece, false, wrote);
    left -= piece;
  } while (ok && left);
  wroteBack(file, wrote);
  co_return ok;
}

void Volume::State::wroteBack(File &file, bool wrote) {
  file.datedBefore = false;
  if (!wrote) {
    return;
  }
  recount(file);

  // Reported now rather than when the write was granted, which is before the data is written. The
  // collected data is in the cache every reader maps, so a woken watcher reads it.
  if (!file.stale) {
    changed(file.parent, file.name, ::ChangeKind::CHANGED);
  }
}

void Volume::State::settle(File &file) {
  auto before = file.shown.of(file.size);
  if (file.shown.settle()) {
    showHeld(file, before);
  }
}

void Volume::State::showHeld(File &file, uint64_t before) {
  file.state.publish(file.shown, file.size, file.modified, file.allocated);
  if ((file.shown.of(file.size) > before) && !file.stale) {
    changed(file.parent, file.name, ::ChangeKind::CHANGED);
  }
}

base::Async<bool> Volume::State::writeCollected(File &file, const Held &scratch,
                                                const uint8_t *&plain, std::vector<uint8_t> &kept,
                                                uint64_t at, uint64_t length, uint64_t dirty,
                                                uint64_t limit) {
  auto blockSize = reader->blockSize();
  auto pages = length / kPageSize;
  for (uint64_t page = 0; page < pages;) {
    if (!(dirty & (uint64_t{1} << page))) {
      ++page;
      continue;
    }

    // Consecutive returned pages are written as one transfer.
    uint64_t run = 1;
    while ((page + run < pages) && (dirty & (uint64_t{1} << (page + run)))) {
      ++run;
    }

    auto from = at + page * kPageSize;
    auto bytes = run * kPageSize;
    if (from >= limit) {
      break;
    }
    if (from + bytes > limit) {
      bytes = limit - from;
    }

    // A format that moves bytes itself takes them whole, up to the file's last byte rather than
    // the end of its page, which would lengthen the file where the format keeps it.
    if (format->movesBytes()) {
      auto end = std::min<uint64_t>(from + bytes, file.size);
      if ((end > from) && !co_await format->store(*reader, file.inode, from,
                                                  scratch.data() + page * kPageSize, end - from)) {
        co_return false;
      }
      page += run;
      continue;
    }

    for (uint64_t moved = 0; moved < bytes;) {
      // New blocks, for a format that places its writes, or where the bytes are.
      auto where = format->places()
                       ? co_await format->place(*reader, file.inode, from + moved, bytes - moved)
                       : co_await format->extent(*reader, file.inode, from + moved);

      // A format may stop at the file's last byte, but must cover every byte in the file for
      // which the pager granted a write.
      if (!where.length) {
        co_return (from + moved) >= file.size;
      }
      if (!where.block) {
        co_return false;
      }

      auto chunk = bytes - moved;
      if (where.length < chunk) {
        chunk = where.length;
      }
      auto blocks = static_cast<uint32_t>(chunk / blockSize);
      if (!blocks) {
        co_return false;
      }

      // A run under a key is encrypted in the buffer, which goes to the device; `plain` keeps what
      // the file holds for wrote() and for a retry, copied now if a conversion put this run under
      // a key since the format said it does not encrypt.
      auto count = uint64_t{blocks} * blockSize;
      if (where.key && (plain == scratch.data())) {
        kept.assign(scratch.data(), scratch.data() + length);
        plain = kept.data();
      }
      if (where.key &&
          !co_await format->sending(*reader, file.inode, where.block,
                                    scratch.data() + page * kPageSize + moved, count, where.key)) {
        co_return false;
      }
      if (!co_await reader->writeFrom(where.block, blocks, scratch, page * kPageSize + moved)) {
        co_return false;
      }

      // Formats whose pointers include a checksum see the exact bytes sent to the device, once
      // they are there.
      for (uint64_t told = 0; told < count; told += kPageSize) {
        if (!co_await format->wrote(*reader, file.inode, from + moved + told,
                                    plain + page * kPageSize + moved + told,
                                    std::min<uint64_t>(kPageSize, count - told))) {
          co_return false;
        }
      }
      moved += count;
    }

    page += run;
  }

  co_return true;
}

base::Async<bool> Volume::State::writePiece(File &file, uint64_t most, bool withdraw, bool &wrote) {
  if (!active) {
    co_return false;
  }
  if (file.released || (file.pending.empty() && file.granted.empty())) {
    co_return true;
  }

  if (format->gone(file.inode)) {
    desktop::base::logWarning("What was written to %s is lost: another machine removed or replaced "
                              "it first.",
                              file.name.c_str());
    file.pending.clear();
    file.granted.clear();
    forgetPages(file, file.size);
    drained.notify();
    co_return false;
  }

  // The buffers nothing is being written from: one, and more as stores go on beside each other.
  std::vector<Held> idle;
  idle.push_back(co_await reader->claim());
  if (!idle.back()) {
    co_return false;
  }

  // Until this returns, however it does.
  struct Writing {
    bool &writing;
    explicit Writing(bool &flag) : writing(flag) { writing = true; }
    ~Writing() { writing = false; }
  } writing(file.writing);

  auto ok = true;
  auto collectedAny = false;

  // Up to the last page the file reaches into, no further.
  //
  // Not the length rounded to a device block: a format with blocks larger than the device's cannot
  // write part of one, since its checksum covers the whole block. So the whole page is offered and
  // the format's extent() says how much it takes; a format stopping at the file's last byte is
  // handled below.
  auto limit = ((file.size + kPageSize - 1) / kPageSize) * kPageSize;

  // A failed transfer left a snapshot in ordinary memory. Retry it before collecting newer
  // grants, so a later write to the same page cannot be overwritten by an older snapshot.
  while (!file.pending.empty()) {
    // Copied, since a volume withdrawn meanwhile drops it.
    const auto run = file.pending.front();
    memcpy(idle.front().data(), run.bytes.data(), run.length);
    const uint8_t *pending = run.bytes.data();
    std::vector<uint8_t> unused;
    if (!co_await writeCollected(file, idle.front(), pending, unused, run.offset, run.length,
                                 run.dirty, limit)) {
      desktop::base::logError("Retrying a file write to its volume failed.");
      co_return false;
    }
    if (!file.pending.empty()) {
      file.pending.erase(file.pending.begin());
    }
  }

  // The lock keeps new grants out until these runs have been collected. A write after collection
  // faults again and its new grant is handled by the next writeback.
  auto runs = file.granted.take(most);

  // On a volume changed elsewhere, a file holding grants keeps what it holds here over what a
  // listing says (see refresh), so its clean pages' grants are taken back first: dirty pages keep
  // theirs and are collected below, and a store to a clean one asks again, after this. See
  // Format::changedElsewhere.
  //
  // So are they when the volume holds too much, since a clean page granted counts as held: it can
  // be written without asking.
  auto keepsGrants = !withdraw && !format->changedElsewhere();
  if (!keepsGrants) {
    for (const auto &run : runs) {
      (void)base::pagerRevokeWrites(pager.handle(), file.pages.handle(), run.offset, run.length);
    }
  }

  // What was collected and is on its way to the volume: one buffer of it at a time, or as many as
  // the format stores at once.
  struct Store {
    Held scratch;
    uint64_t at = 0;
    uint64_t length = 0;
    uint64_t dirty = 0;

    // What was collected, kept apart in `plain` when the format encrypts in the buffer.
    std::vector<uint8_t> plain;
    const uint8_t *collected = nullptr;
    std::list<File::Sending>::iterator sending;
    std::unique_ptr<base::Async<bool>> written;
  };
  std::list<Store> stores;
  auto began = base::MonotonicClock::now();
  auto finish = [&]() -> base::Async<bool> {
    auto stored = true;
    uint64_t bytes = 0;
    for (auto &store : stores) {
      auto written = co_await *store.written;
      file.sending.erase(store.sending);
      bytes += static_cast<uint64_t>(std::popcount(store.dirty)) * kPageSize;
      if (!written) {
        // Collection has already cleaned the cached pages, which may now be reclaimed. Keep the
        // exact bytes until a retry succeeds, including pages written before the failing block.
        file.pending.push_back(
            {store.at, store.length, store.dirty,
             std::vector<uint8_t>(store.collected, store.collected + store.length)});
        stored = false;
      }
      idle.push_back(std::move(store.scratch));
    }
    if (stored && bytes) {
      auto took = std::chrono::duration_cast<std::chrono::microseconds>(
          base::MonotonicClock::now() - began);
      pace.wrote(bytes, static_cast<uint64_t>(took.count()));
    }
    stores.clear();
    co_return stored;
  };

  // Where collection stopped if it failed: the run, and how far into it.
  size_t which = 0;
  uint64_t done = 0;
  for (; which < runs.size(); ++which) {
    const auto &run = runs[which];
    for (done = 0; done < run.length;) {
      auto at = run.offset + done;
      if (at >= limit) {
        break;
      }

      auto want = run.length - done;
      if (want > reader->claimSize()) {
        want = reader->claimSize();
      }

      // Another buffer if one is free, or those in use once they are written.
      if (idle.empty()) {
        if (auto another = reader->spare()) {
          idle.push_back(std::move(another));
        } else if (!co_await finish()) {
          ok = false;
          break;
        }
      }
      auto &scratch = idle.back();

      // What the kernel actually returns is a subset of what was granted: pages collected by an
      // earlier flush are clean, and reclaimed pages are gone. The result has a bit per page
      // returned.
      //
      // One that fails part way names what it returned before that, which is clean now and has to
      // be written all the same. The rest keeps its grants.
      uint64_t dirty = 0;
      auto collectedAll =
          base::pagerCollectPages(pager.handle(), file.pages.handle(), at, scratch.pages().handle(),
                                  want, &dirty) == SystemCallError::kSuccess;
      ok = collectedAll;

      // A grant covers every present page in the run, but only the pages the process has touched
      // are dirty. Collection revokes the dirty pages' grants; clean pages remain backed and can
      // become dirty later without another pager request. Keep those pages in the pending set.
      auto pages = want / kPageSize;
      for (uint64_t page = 0; page < pages;) {
        if (dirty & (uint64_t{1} << page)) {
          ++page;
          continue;
        }
        auto first = page;
        while ((page < pages) && !(dirty & (uint64_t{1} << page))) {
          ++page;
        }
        if (keepsGrants || !collectedAll) {
          file.granted.add({at + first * kPageSize, (page - first) * kPageSize});
        }
      }

      if (!dirty) {
        done += want;
        if (!ok) {
          break;
        }
        continue;
      }

      auto &store = stores.emplace_back();
      store.scratch = std::move(scratch);
      idle.pop_back();
      store.at = at;
      store.length = want;
      store.dirty = dirty;
      if (format->encrypts()) {
        store.plain.assign(store.scratch.data(), store.scratch.data() + want);
      }
      store.collected = store.plain.empty() ? store.scratch.data() : store.plain.data();

      collectedAny = true;
      wrote = true;
      store.sending =
          file.sending.insert(file.sending.end(), File::Sending{at, want, dirty, &store.collected});
      for (auto &reading : file.readings) {
        reading.overtaken =
            reading.overtaken || !file.unsent(reading.offset, reading.length).empty();
      }
      if (stores.size() == 1) {
        began = base::MonotonicClock::now();
      }
      store.written.reset(new base::Async<bool>(writeCollected(
          file, store.scratch, store.collected, store.plain, at, want, dirty, limit)));
      if ((stores.size() >= format->storesAtOnce()) && !co_await finish()) {
        ok = false;
      }

      done += want;
      if (!ok) {
        break;
      }
    }

    if (!ok) {
      break;
    }
  }
  if (!co_await finish()) {
    ok = false;
  }

  // What was not collected keeps its grant. What was is not granted again, even though its
  // transfer failed: its pages are write-protected, and a store to one asks the format again. The
  // retry writes the pending copy to wherever the format puts the page by then.
  if (!ok) {
    if (which < runs.size()) {
      const auto &run = runs[which];
      file.granted.add({run.offset + done, run.length - done});
      for (auto after = which + 1; after < runs.size(); ++after) {
        file.granted.add(runs[after]);
      }
    }
    desktop::base::logError("Writing a file back to its volume failed.");
  }

  // Stores to pages still granted from before the last writeback never asked, so unless something
  // dated the file since, they are dated now, at most a flush interval late. Those this pass
  // collects next go with them.
  if (collectedAny && !file.dated && !file.datedBefore) {
    (void)co_await date(file);
    file.dated = false;
    file.datedBefore = true;
  }

  drained.notify();
  co_return ok;
}

base::Async<bool> Volume::State::flushEverything() {
  if (!active) {
    co_return false;
  }

  auto ok = true;
  for (size_t index = 0; index < files.size(); ++index) {
    ok = (co_await writeBack(index)) && ok;
  }

  // The data is written; the format's metadata changes are not yet. A format that publishes a new
  // tree rather than overwriting does all its writing here, with whatever internal barriers it
  // needs.
  ok = (co_await format->commit(*reader)) && ok;

  // One barrier after all files rather than per file: it is a device property, so per-file barriers
  // would repeat the same wait.
  co_return (co_await reader->flush()) && ok;
}

base::Task Volume::State::flusher() {
  while (active) {
    // Rearmed each time rather than periodic: this waits for a quiet interval after the last flush.
    // An idle volume costs one wakeup every five seconds, and a busy one does not accumulate
    // deadlines behind a writeback still in progress.
    flushTimer.setAfter(std::chrono::microseconds(kFlushInterval),
                        std::chrono::microseconds(kFlushInterval / 2));
    co_await base::Awaitable(executor, flushTimer.handle());
    if (active) {
      (void)co_await flushEverything();
    }

    // After the commit, which is what makes the blocks it replaced free.
    if (active && !discarding) {
      discarding = true;
      executor.spawn(discardPass());
    }
    if (active && !readOnly && !scrubbing) {
      scrubbing = true;
      executor.spawn(scrubPass());
    }
    startConverting();
  }
}

void Volume::State::startConverting() {
  Encryption encryption;
  if (!active || readOnly || !settled || converting || !format->encryption(encryption) ||
      !encryption.converting) {
    return;
  }
  if (!encryption.stopped.empty() && (base::MonotonicClock::now() < convertRetry)) {
    return;
  }
  converting = true;
  executor.spawn(convertPass());
}

base::Task Volume::State::convertPass() {
  if (!co_await format->convertPass(*reader)) {
    convertRetry = base::MonotonicClock::now() + std::chrono::minutes(1);
  }
  converting = false;
}

base::Task Volume::State::discardPass() {
  (void)co_await format->discardFree(*reader);
  discarding = false;
}

base::Task Volume::State::scrubPass() {
  ScrubReport report;
  (void)co_await format->scrub(*reader, false, !readOnly, report);
  scrubbing = false;
}

base::Async<SystemCallError> Volume::State::resize(size_t index, uint64_t size) {
  auto held = co_await files[index]->writeLock.lock();
  co_return co_await resizeLocked(index, size);
}

base::Async<SystemCallError> Volume::State::resizeLocked(size_t index, uint64_t size) {
  auto &file = *files[index];
  if (file.released) {
    co_return SystemCallError::kNoMemory;
  }
  dropAhead(file);

  auto before = file.size;

  // A program or library something is running is not cut short under it. A writable mapping of the
  // pages, held while the length changes, is refused while one is (kernel/memory/memory.md#images),
  // and keeps it from starting meanwhile.
  base::Vmar fence;
  if ((size < before) && file.extent) {
    try {
      fence = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
      fence.map(file.pages, kPageSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
                fence.start());
    } catch (const BusyException &) {
      co_return SystemCallError::kBusy;
    } catch (...) {
      co_return SystemCallError::kNoMemory;
    }
  }

  // Runs past the old or new end are no longer known to be allocated: a shorter file freed their
  // blocks, and the page the old length ended in was allocated only up to that length, which on a
  // format with blocks smaller than a page leaves the rest of it unbacked. Dropping them makes the
  // next File.allocate over them ask the format. See File::Granted. A format that backs whole pages
  // backed that page to its end, so a file growing keeps the run over it: a program appending a
  // little at a time would otherwise write the file back at every write, and each time the format
  // would have to move the last page to a new block.
  auto allocated = ((size >= before) && format->allocatesPages())
                       ? roundUp(before, kPageSize)
                       : roundDown(std::min(before, size), kPageSize);
  uint64_t reach = allocated;
  for (const auto &run : file.granted) {
    reach = std::max(reach, run.offset + run.length);
  }
  auto trimming = reach > allocated;

  // The kernel lets a granted clean page be written without asking, and writeback collects only
  // the runs recorded here, so a page whose run is dropped must stop being granted there too.
  // Otherwise a store to it would be dirty for good and never reach the volume. Withdrawn before
  // writing back, so no store lands between the collection and the drop: one after this asks, and
  // waits for the write lock this holds. Dirty pages keep their grants and are collected below.
  if (trimming && (base::pagerRevokeWrites(pager.handle(), file.pages.handle(), allocated,
                                           reach - allocated) != SystemCallError::kSuccess)) {
    co_return SystemCallError::kNoMemory;
  }

  // Write everything back first when shrinking, or when a run is about to be dropped: shrinking
  // frees blocks, and a page collected afterwards would be written to blocks the file no longer
  // owns, and a dropped run's dirty pages would never be collected. A file growing from a page
  // boundary, as one written from start to end in page-sized writes does, needs neither, and
  // writing it back on every write would make each one wait for the device.
  if (((size < before) || trimming) && !co_await writeBackLocked(index)) {
    co_return SystemCallError::kNoMemory;
  }

  Entry updated;
  if (auto status = co_await format->truncate(*reader, placeOf(file), size, now(), updated);
      status != SystemCallError::kSuccess) {
    co_return status;
  }

  record(file, updated);

  file.granted.drop(allocated, UINT64_MAX);

  // Discard what the file no longer contains. The pages know nothing about lengths, so a file
  // truncated and grown again would otherwise read back its old contents.
  //
  // Start from the page the new length ends in: part of it is file and part is now slack, which
  // must read as zero but currently holds old data.
  if ((size < before) && file.extent) {
    auto from = roundDown(size, kPageSize);
    if (from < file.extent) {
      base::pagerDiscardPages(pager.handle(), file.pages.handle(), from,
                              static_cast<size_t>(file.extent - from));
    }
  }

  // The pageset grows with the file but never shrinks: mappings keep their windows, so shrinking
  // would leave addresses inside a window that no longer resolve. A shorter file is a shorter
  // length over the same pages.
  auto wanted = size ? roundUp(size, kPageSize) : kPageSize;
  if (wanted > file.extent) {
    try {
      file.pages.resize(static_cast<size_t>(wanted));
      file.extent = wanted;
    } catch (...) {
      co_return SystemCallError::kNoMemory;
    }
  }

  co_return SystemCallError::kSuccess;
}

Volume::State::State(base::Executor &running, std::unique_ptr<Format> reading,
                     std::unique_ptr<Reader> volume)
    : executor(running), format(std::move(reading)), reader(std::move(volume)),
      port(base::PortRef::create()), pager(base::PagerRef::create(port)),
      flushTimer(base::TimerRef::create()) {}

Volume::State::~State() = default;

Volume::Volume(base::Executor &executor, std::unique_ptr<Format> format,
               std::unique_ptr<Reader> reader)
    : state_(std::make_unique<State>(executor, std::move(format), std::move(reader))) {}

Volume::~Volume() = default;

const std::string &Volume::label() const { return state_->format->label(); }

const std::string &Volume::identifier() const { return state_->format->identifier(); }

std::string Volume::seal() const { return state_->format->seal(); }

base::Async<bool> Volume::verify() {
  while (state_->verified == State::Verified::kRunning) {
    auto signal = base::Channel::create();
    state_->verifyWaiters.push_back(std::move(signal.first));
    (void)co_await base::Awaitable(state_->executor, signal.second.handle());
  }

  if (state_->verified == State::Verified::kNotYet) {
    state_->verified = State::Verified::kRunning;
    auto passed = co_await state_->format->verify(*state_->reader);
    state_->verified = passed ? State::Verified::kPassed : State::Verified::kFailed;

    // Closing each waiter's other end is what wakes it.
    state_->verifyWaiters.clear();
  }

  co_return state_->verified == State::Verified::kPassed;
}

const char *Volume::format() const { return state_->format->name(); }

base::Async<bool> Volume::space(Space &into) {
  // A locked volume was probed and not opened, so its format knows nothing of its space.
  if (state_->format->locked()) {
    co_return false;
  }
  co_return co_await state_->format->space(*state_->reader, into);
}

bool Volume::readOnly() const { return state_->readOnly; }

void Volume::restrict() { state_->readOnly = true; }

base::Async<bool> Volume::mount() {
  if (!co_await state_->reader->describe()) {
    co_return false;
  }

  if (!co_await state_->format->probe(*state_->reader)) {
    co_return false;
  }

  // Recognized, and opened only once it is given its key.
  if (state_->format->locked()) {
    co_return true;
  }

  co_return co_await open();
}

bool Volume::locked() const { return state_->format->locked(); }

bool Volume::userVolume() const { return state_->format->userVolume(); }

base::Async<bool> Volume::unlock(uint16_t generation, const std::vector<uint8_t> &key) {
  if (!state_->format->locked()) {
    co_return false;
  }
  if (!co_await state_->format->unlock(*state_->reader, generation, key.data(), key.size())) {
    co_return false;
  }

  // A generation the volume is partly under, given before the one that opens it.
  if (state_->format->locked()) {
    co_return true;
  }
  co_return co_await open();
}

base::Async<bool> Volume::convert(uint16_t generation, const std::vector<uint8_t> &key) {
  if (state_->readOnly || state_->format->locked() || !state_->active) {
    co_return false;
  }

  // Writeback under way when the key changes goes to the device under the old one, and a file's
  // writeback holds its lock, so writing every file back, each under its lock, waits it all out.
  // Only then may the pass go over what the volume holds, or something it went over could get a
  // block under the old key afterward.
  state_->settled = false;
  auto started =
      co_await state_->format->convert(*state_->reader, generation, key.data(), key.size());
  (void)co_await state_->flushEverything();
  state_->settled = true;
  state_->startConverting();
  co_return started;
}

bool Volume::encryption(Encryption &into) const { return state_->format->encryption(into); }

base::Async<bool> Volume::readKeyArea(std::vector<uint8_t> &into) {
  co_return co_await state_->format->readKeyArea(*state_->reader, into);
}

base::Async<bool> Volume::writeKeyArea(const std::vector<uint8_t> &from) {
  co_return !state_->reader->readOnly() &&
      co_await state_->format->writeKeyArea(*state_->reader, from);
}

base::Async<bool> Volume::renewIdentity() {
  co_return !state_->reader->readOnly() && co_await state_->format->renewIdentity(*state_->reader);
}

base::Async<bool> Volume::setUserVolume(bool userVolume) {
  co_return !state_->reader->readOnly() &&
      co_await state_->format->setUserVolume(*state_->reader, userVolume);
}

base::Async<SystemCallError> Volume::setLabel(const std::string &label) {
  if (state_->readOnly || state_->format->locked()) {
    co_return SystemCallError::kNoCall;
  }
  co_return co_await state_->format->setLabel(*state_->reader, label, state_->now());
}

base::Async<bool> Volume::open() {
  // The most this volume can allow: what the device and the volume itself permit. A mount wanting
  // less uses restrict().
  //
  // Determined after probing, since the format may read read-only status from the volume (a sealed
  // one does).
  state_->readOnly = state_->reader->readOnly() || state_->format->readOnly();

  // The root has no entry to describe it, so no time; its mode the format read while probing. See
  // Directory.info in services/filesystem.capnp.
  auto status = SystemCallError::kSuccess;
  if (!co_await state_->openDirectory(state_->format->root(), 0, state_->format->rootMode(), false,
                                      0, status)) {
    co_return false;
  }

  // Only once the volume is readable, so that a pager exists exactly when there is something for it
  // to answer about.
  state_->executor.spawn(state_->serve());
  if (state_->format->changedElsewhere()) {
    state_->executor.spawn(state_->awaitBreaks());
  }

  // A conversion the volume was part way through when it was last mounted goes on. Nothing has
  // been written under the old key since it started.
  state_->startConverting();
  co_return true;
}

void Volume::copyAlsoFrom(std::function<std::vector<Volume *>()> others) {
  state_->copiedFrom = [others = std::move(others)] {
    std::vector<State *> states;
    for (auto *other : others()) {
      states.push_back(other->state_.get());
    }
    return states;
  };
}

ChannelHandle Volume::serveRoot() {
  for (auto &directory : state_->directories) {
    if (!directory->stale && (directory->inode == state_->format->root())) {
      return state_->serveDirectory(*directory);
    }
  }

  return ChannelHandle();
}

base::Async<bool> Volume::flush() {
  // A read-only volume has nothing dirty, and asking the device for an unneeded barrier would turn
  // a stop into a wait. Nor has a locked one, which nothing has opened.
  if (state_->readOnly || state_->format->locked()) {
    co_return true;
  }

  if (!co_await state_->flushEverything()) {
    co_return false;
  }

  // Every volume's flush (Vfs.flush), which sync() asks and which comes before the machine stops or
  // sleeps, so discards cannot wait for a quiet volume. A failure costs the next mount a pass over
  // every free block, not data, so it does not fail the flush.
  if (state_->active) {
    (void)co_await state_->format->settleDiscards(*state_->reader);
  }
  co_return true;
}

base::Async<SystemCallError> Volume::snapshot(const std::string &name) {
  if (state_->readOnly || state_->format->locked() || !state_->active) {
    co_return SystemCallError::kAccessDenied;
  }

  // Flush everything written through mappings first, so the snapshot matches what readers see.
  if (!co_await state_->flushEverything()) {
    co_return SystemCallError::kUnexpected;
  }

  co_return co_await state_->format->snapshot(*state_->reader, name, state_->now());
}

base::Async<bool> Volume::scrub(ScrubReport &into) {
  if (state_->format->locked()) {
    co_return false;
  }

  // Written back first, so the pass reads what the volume holds as readers see it. A replica's
  // copies are repaired as a writable volume's are.
  if (!state_->readOnly && !co_await state_->flushEverything()) {
    co_return false;
  }
  co_return co_await state_->format->scrub(*state_->reader, true,
                                           !state_->readOnly || state_->maintains(), into);
}

base::Async<bool> Volume::repair(bool holes, ScrubReport &into) {
  auto repaired = co_await state_->reader->describe() &&
                  co_await state_->format->repair(*state_->reader, holes, into);
  if (repaired) {
    (void)co_await state_->reader->flush();
  }
  detach();
  co_return repaired;
}

base::Async<bool> Volume::listSnapshots(std::vector<SnapshotInfo> &into) {
  if (state_->format->locked()) {
    co_return false;
  }
  co_return co_await state_->format->listSnapshots(*state_->reader, into);
}

base::Async<SystemCallError> Volume::forgetSnapshot(const std::string &name) {
  if ((state_->readOnly && !state_->maintains()) || state_->format->locked() || !state_->active) {
    co_return SystemCallError::kAccessDenied;
  }

  if (!co_await state_->flushEverything()) {
    co_return SystemCallError::kUnexpected;
  }

  co_return co_await state_->format->forgetSnapshot(*state_->reader, name);
}

// Not written back: what is written now is lost once the volume reverts.
base::Async<SystemCallError> Volume::revert(const std::string &name) {
  if ((state_->readOnly && !state_->maintains()) || state_->format->locked() || !state_->active) {
    co_return SystemCallError::kAccessDenied;
  }
  co_return co_await state_->format->revert(*state_->reader, name);
}

base::Async<SystemCallError> Volume::openSnapshot(const std::string &name,
                                                  std::unique_ptr<Format> &into) {
  if (state_->format->locked() || !state_->active) {
    co_return SystemCallError::kAccessDenied;
  }
  co_return co_await state_->format->openSnapshot(*state_->reader, name, into);
}

std::string Volume::State::pathOf(Inode parent, std::string name) const {
  auto path = std::move(name);

  // Bounded as in within().
  for (size_t steps = 0; (parent != format->root()) && (steps <= directories.size()); ++steps) {
    const auto *at = heldDirectory(parent);
    const auto *above = at ? heldDirectory(at->parent) : nullptr;
    if (!above) {
      break;
    }
    auto entry = std::find_if(above->entries.begin(), above->entries.end(), [&](const auto &held) {
      return (held.kind == Kind::kDirectory) && (held.inode == parent);
    });
    if (entry == above->entries.end()) {
      break;
    }
    path = entry->name + "/" + path;
    parent = above->inode;
  }
  return path;
}

std::vector<std::string> Volume::writing() const {
  std::set<size_t> changing;
  for (const auto &served : state_->fileChannels) {
    if (served.service->changed() && State::attended(served)) {
      changing.insert(served.service->index());
    }
  }
  for (const auto &file : state_->files) {
    if (file->stored && !file->released && !state_->unmapped(file->index)) {
      changing.insert(file->index);
    }
  }

  std::set<std::string> paths;
  for (auto index : changing) {
    const auto &file = *state_->files[index];
    paths.insert(file.stale ? std::string() : state_->pathOf(file.parent, file.name));
  }
  for (const auto &directory : state_->directories) {
    for (const auto &[name, turn] : directory->turns) {
      paths.insert(directory->stale ? std::string() : state_->pathOf(directory->inode, name));
    }
  }
  return {paths.begin(), paths.end()};
}

base::Async<bool> Volume::eject() {
  if (state_->active && !state_->readOnly && !state_->format->locked()) {
    // Refuses every change asked for from here on. Those already let in to a name are waited for,
    // and to a file they hold its lock, which writing it back waits for.
    state_->readOnly = true;
    auto epoch = state_->epoch;
    for (size_t index = 0; index < state_->directories.size(); ++index) {
      auto &directory = *state_->directories[index];
      while (!directory.turns.empty()) {
        auto name = directory.turns.begin()->first;
        (void)co_await state_->claim(directory, name);
      }
    }

    if (!co_await state_->flushEverything()) {
      // Writable again, unless it was withdrawn or became a replica meanwhile.
      state_->readOnly = !state_->active || (state_->epoch != epoch);
      co_return false;
    }
    if (state_->active) {
      (void)co_await state_->format->settleDiscards(*state_->reader);
    }
  }
  detach();
  co_return true;
}

void Volume::detach() {
  if (!state_->active) {
    return;
  }

  state_->active = false;
  state_->readOnly = true;
  state_->flushTimer.cancel();
  state_->flushTimer = {};
  state_->withdrawServed();
  state_->reader->cancel();
  state_->format->detached();
  state_->drained.notify();
}

void Volume::State::withdrawServed() {
  ++epoch;
  filesByInode.clear();
  filesByPlace.clear();
  for (auto &file : files) {
    dropAhead(*file);
    file->granted.clear();
    file->pending.clear();
    file->stale = true;
    if (file->extent) {
      (void)base::pagerDiscardPages(pager.handle(), file->pages.handle(), 0,
                                    static_cast<size_t>(file->extent));
    }
    (void)base::pagerDetachPageset(pager.handle(), file->pages.handle());
  }

  for (auto &directory : directories) {
    directory->stale = true;
    directory->changes.wake();
  }
}

base::Async<SystemCallError> Volume::send(const std::string &name, const std::string &from,
                                          std::unique_ptr<Sending> &into) {
  if (state_->format->locked() || !state_->active) {
    co_return SystemCallError::kAccessDenied;
  }
  co_return co_await state_->format->send(*state_->reader, name, from, into);
}

base::Async<SystemCallError> Volume::receive(Incoming &from, std::string &snapshot) {
  if (state_->format->locked() || !state_->active || state_->reader->readOnly()) {
    co_return SystemCallError::kAccessDenied;
  }

  // What was written to a volume about to become a replica is written back first, which the format
  // then finds it holds, and refuses the stream. Once it is taken, nothing is written but by the
  // format, and nothing served before is served again: it may be gone, or hold other bytes.
  if (!state_->readOnly && !co_await state_->flushEverything()) {
    co_return SystemCallError::kUnexpected;
  }
  auto started = false;
  auto status = co_await state_->format->receive(
      *state_->reader, from,
      [this, &started] {
        started = true;
        state_->readOnly = true;
        state_->withdrawServed();
      },
      snapshot);

  // Served again from its root, as the format now has it.
  auto opened = SystemCallError::kSuccess;
  if (started && state_->active &&
      !co_await state_->openDirectory(state_->format->root(), 0, state_->format->rootMode(), false,
                                      0, opened)) {
    desktop::base::logError("The root of %s could not be read once it received a stream.",
                            state_->format->label().c_str());
  }
  co_return status;
}

bool Volume::replica(Replica &into) const { return state_->format->replica(into); }
} // namespace desktop::filesystem
