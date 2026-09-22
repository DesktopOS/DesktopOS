/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   A mounted volume and everything served out of it
 *   Desktop File System Library
 **********************************************************/
#include <base/channel.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/rpc/server.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <base/trace.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/changes.h>
#include <filesystem/entry.h>
#include <filesystem/name.h>
#include <filesystem/volume.h>
#include <string.h>
#include <utility>

namespace desktop::filesystem {
namespace {

constexpr size_t kPageSize = 0x1000;

// How often a volume writes back what has been written to it. Five seconds, because the kernel will
// not push a dirty page out on its own -- it declines to reclaim one instead -- so this is both
// when a file reaches the disk without anybody asking and when the memory holding it becomes
// collectable again. See services/files.md.
constexpr uint64_t kFlushInterval = 5000000;

uint64_t roundUp(uint64_t value, uint64_t to) { return (value + to - 1) / to * to; }

uint64_t roundDown(uint64_t value, uint64_t to) { return value / to * to; }
} // namespace

class DirectoryService;
class FileService;

// Everything one mounted volume holds, out of line so that the header costs its includers nothing.
struct Volume::State {
  base::Executor &executor;
  std::unique_ptr<Format> format;
  std::unique_ptr<Reader> reader;

  // The pager's port, bound to the executor's so that a request arrives as one more thing the loop
  // has to do rather than as a thread of its own.
  base::Port port;
  base::Pager pager;
  base::Timer flushTimer;
  bool active = true;

  // One open file: what the format calls it, how long it is, and the pages that are its cache. Two
  // openings of one name are handed the same pageset, which is the whole of the caching model.
  //
  // Held by pointer and never moved, because the pager's key is the index and the fill path holds a
  // reference across a disk read.
  struct File {
    Inode inode = 0;
    uint64_t size = 0;
    base::Pageset pages;

    // What the directory entry this was opened from said. Held rather than re-read, because the
    // entry is what knows and a file has no record of its own to go back to.
    uint64_t modified = 0;
    bool readOnly = false;
    bool executable = false;

    // Whether this file's bytes have to be produced rather than read from where the format says
    // they are. See Format::fetch.
    bool compressed = false;

    // Where its record is, which is what changing the file needs: a file's length and its first
    // block live in the entry its parent holds, and an inode is not enough to find that.
    Inode parent = 0;
    std::string name;

    // How much of the pageset the file's own bytes reach, which is not its length: a pageset is
    // whole pages and a file ends where it ends. Kept so that growing one knows whether the pages
    // it has are enough.
    uint64_t extent = 0;

    // The runs this has answered a write request for and not yet collected, which is exactly the
    // set of pages that may be dirty -- the kernel drops a page's grant when it collects it, so a
    // page written again asks again. Nothing else here has to track what was written.
    struct Granted {
      uint64_t offset = 0;
      uint64_t length = 0;
    };

    std::vector<Granted> granted;

    // Whether the name this was opened as has gone. Marked rather than removed, because whoever
    // holds its pages is still holding them -- stale means nothing new is handed this one, not that
    // it has ceased to exist. See the note on Volume.
    //
    // Which matters because a format numbers files by where they are: the blocks a removed file
    // occupied go back, and the next file made can be given the same ones and so the same number.
    // Matching that against what is held here would hand out a file that was thrown away.
    bool stale = false;
  };

  std::vector<std::unique_ptr<File>> files;

  // Whether nothing may change this volume.
  bool readOnly = true;

  // Directories decoded once and held, keyed the same way. A directory is read where it is opened
  // rather than where it is first asked about, which is what lets every handler answer without
  // waiting.
  struct Directory {
    Inode inode = 0;
    std::vector<Entry> entries;

    // What the entry this was opened from said, as File carries it. Zero for the root, which has
    // no parent to hold an entry for it.
    uint64_t modified = 0;
    bool readOnly = false;

    // And the same, for the same reason: a removed directory's blocks are ones the next directory
    // made can be given, and what is held here would then be that one's contents.
    bool stale = false;

    // What Directory.watch reports about this directory's names.
    Changes changes;
  };

  std::vector<std::unique_ptr<Directory>> directories;

  // Everything served, kept for as long as this process runs. See the note on Volume.
  std::vector<std::unique_ptr<DirectoryService>> directoryServices;
  std::vector<std::unique_ptr<FileService>> fileServices;
  std::vector<std::unique_ptr<rpc::Directory::Server>> directoryServers;
  std::vector<std::unique_ptr<rpc::File::Server>> fileServers;
  std::vector<base::Channel> held;

  // Both out of line, at the bottom of this file, because the services this holds are only complete
  // there -- and a constructor has to be able to unwind, which means destroying those vectors.
  State(base::Executor &running, std::unique_ptr<Format> reading, std::unique_ptr<Reader> volume);
  ~State();

  // The file at an inode, opening it if this is the first time anything asked. The index is the
  // pager's key for it.
  //
  // Two openings of one file are the same entry, which is what makes the cache one copy of a file
  // however many programs are looking at it. Matched by inode where the format has one -- and by
  // where the record is where it does not, which is a file of no length: FAT calls a file by its
  // first block and a file with none has nothing to be called, so every empty file on a volume
  // would otherwise be the same file.
  size_t openFile(Inode parent, const Entry &entry);

  // The entries of a directory, read if this is the first time anything asked.
  base::Async<Directory *> openDirectory(Inode inode, uint64_t modified = 0, bool readOnly = false);

  ChannelHandle serveDirectory(Directory &directory);
  ChannelHandle serveFile(size_t index);

  base::Task serve();
  base::Task fill(size_t index, uint64_t offset, uint64_t length);

  // Answers a write request: asks the format to find somewhere for the bytes to go, and then tells
  // the kernel the write may proceed. This is where a volume with no room left says so, before the
  // write happens rather than after.
  base::Task permit(size_t index, uint64_t offset, uint64_t length);

  // Takes what was written out of the cache and puts it on the volume. Everything the file has been
  // granted and not yet collected, which is everything that may be dirty.
  base::Async<bool> writeBack(size_t index);

  // The same for every open file, which is what the timer below does.
  base::Async<bool> flushEverything();
  base::Task flusher();

  // Sets a file's length, growing its pages when it grew past them.
  base::Async<bool> resize(size_t index, uint64_t size);

  // Re-reads a directory after something in it changed, so that what is served next is what is
  // there rather than what was.
  base::Async<bool> refresh(Directory &directory);

  // Takes what the format said about a file after changing it and puts it everywhere this holds a
  // copy: the file itself, and the entry its parent directory is serving.
  //
  // Written through rather than re-read, because the format has just said what it wrote and a
  // second listing would be a directory read per write. What must not happen is the two
  // disagreeing: a stale parent entry is what a caller opening the file again would be handed, and
  // it would describe the file as it was before it was written.
  void record(File &file, const Entry &updated);

  // Records a change to a name in the directory with this inode and wakes its watchers. Nothing is
  // recorded when the directory is not held, because a directory nothing has opened is one nothing
  // can be watching.
  //
  // Changes are recorded once what is served reflects them, here and in the directory handlers, so
  // that a watcher that looks at the name as soon as it is woken sees the new state.
  void changed(Inode directory, const std::string &name, ::ChangeKind kind);

  // Marks what is held about a removed name stale: open files under it lose their pending write
  // grants and are not handed out again, and a removed directory's watchers are told it has gone.
  void forget(Inode parent, const std::string &name, Inode removed);

  // Now, in seconds since the epoch, for a record about to be written. Zero when the clock says
  // nothing, which is the same "unknown" a format that records no times answers with.
  uint64_t now() const;

  // Set once the flushing timer is running, so that mounting twice does not start two.
  bool flushing = false;
};

// A directory, and the whole of what a caller holding one may reach.
class DirectoryService : public rpc::Directory::Service {
public:
  DirectoryService(Volume::State &volume, Volume::State::Directory &directory)
      : volume_(volume), directory_(directory) {}

  base::rpc::Handled open(OpenContext context) override {
    if (!available(context)) {
      co_return;
    }
    const auto *entry = findEntry(directory_.entries, context.params().getName().cStr(), false);
    if (!entry) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // A symbolic link is refused here rather than opened as the file whose bytes are its target,
    // which would hand a caller the path where it asked for what the path names. kInvalid is what a
    // directory opened as a file already answers, and it means the same thing: there is something
    // here and it is not what you asked for. A caller that can follow one asks readLink next.
    if (entry->symlink()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    context.handles.file = volume_.serveFile(volume_.openFile(directory_.inode, *entry));
    context.reply();
    co_return;
  }

  base::rpc::Handled create(CreateContext context) override {
    if (!available(context)) {
      co_return;
    }
    std::string name = context.params().getName().cStr();
    auto directory = context.params().getDirectory();

    if (volume_.readOnly || directory_.readOnly) {
      context.fail(SystemCallError::kAccess);
      co_return;
    }

    if (findEntry(directory_.entries, name.c_str(), false) ||
        findEntry(directory_.entries, name.c_str(), true)) {
      context.fail(SystemCallError::kExists);
      co_return;
    }

    Entry made;
    if (!co_await volume_.format->create(*volume_.reader, directory_.inode, name, directory,
                                         volume_.now(), made)) {
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    auto refreshed = co_await volume_.refresh(directory_);
    directory_.changes.record(name, ::ChangeKind::ADDED);
    if (!refreshed) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    // A directory answers with no handle. What a caller does next is openDirectory it, and a call
    // that could answer with either interface is one whose result a caller cannot type.
    if (!directory) {
      context.handles.file = volume_.serveFile(volume_.openFile(directory_.inode, made));
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled rename(RenameContext context) override {
    if (!available(context)) {
      co_return;
    }
    std::string name = context.params().getName().cStr();
    std::string to = context.params().getTo().cStr();

    if (volume_.readOnly || directory_.readOnly) {
      context.fail(SystemCallError::kAccess);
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

    const auto *existing = findEntry(directory_.entries, to.c_str(), false);
    if (!existing) {
      existing = findEntry(directory_.entries, to.c_str(), true);
    }

    // A destination that differs from the source only in case is the source itself, which replacing
    // would remove.
    if (existing && (!context.params().getReplace() || filesystem::sameName(name, to))) {
      context.fail(SystemCallError::kExists);
      co_return;
    }

    // Copied before anything yields, which can refresh the entries these point into.
    auto from = source->name;
    auto replaced = existing != nullptr;
    auto displaced = replaced ? existing->name : std::string();
    if (replaced) {
      if (existing->directory() != source->directory()) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }

      auto removed = existing->inode;
      if (!co_await volume_.format->remove(*volume_.reader, directory_.inode, displaced)) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }

      volume_.forget(directory_.inode, displaced, removed);
    }

    Entry renamed;
    if (!co_await volume_.format->rename(*volume_.reader, directory_.inode, name, to, renamed)) {
      if (replaced) {
        (void)co_await volume_.refresh(directory_);
        directory_.changes.record(displaced, ::ChangeKind::REMOVED);
      }

      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    // What a file knows about itself includes what it is called, because that is how its record is
    // found again. A file open across a rename keeps its pages and follows its name.
    for (auto &file : volume_.files) {
      if (!file->stale && (file->parent == directory_.inode) && (file->name == from)) {
        file->name = to;
      }
    }

    auto refreshed = co_await volume_.refresh(directory_);
    directory_.changes.record(from, ::ChangeKind::REMOVED);
    directory_.changes.record(to, replaced ? ::ChangeKind::CHANGED : ::ChangeKind::ADDED);
    if (!refreshed) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled setModified(SetModifiedContext context) override {
    if (!available(context)) {
      co_return;
    }
    std::string name = context.params().getName().cStr();

    if (volume_.readOnly || directory_.readOnly) {
      context.fail(SystemCallError::kAccess);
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
    if (found->readOnly) {
      context.fail(SystemCallError::kAccess);
      co_return;
    }
    auto stored = found->name;

    Entry updated;
    if (!co_await volume_.format->setModified(*volume_.reader, directory_.inode, name,
                                              context.params().getModified(), updated)) {
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    for (auto &entry : directory_.entries) {
      if (filesystem::sameName(entry.name, name)) {
        entry = updated;
        break;
      }
    }

    // Open descriptions carry the attributes their parent's entry supplied. Keep every cached
    // view in step with the entry just written so stat() through an existing descriptor and after
    // reopening report the same value.
    for (auto &file : volume_.files) {
      if (!file->stale && (file->parent == directory_.inode) &&
          filesystem::sameName(file->name, name)) {
        volume_.record(*file, updated);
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

  base::rpc::Handled remove(RemoveContext context) override {
    if (!available(context)) {
      co_return;
    }
    std::string name = context.params().getName().cStr();

    if (volume_.readOnly || directory_.readOnly) {
      context.fail(SystemCallError::kAccess);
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

    // Taken before the removal, because what is held about it is found by the number the format
    // gave it and the entry that carries that number is about to go. The stored spelling is what
    // open files and watchers know it by.
    auto removed = entry->inode;
    auto stored = entry->name;

    // Removal releases storage immediately; open mappings do not retain POSIX unlink semantics.
    if (!co_await volume_.format->remove(*volume_.reader, directory_.inode, name)) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }

    volume_.forget(directory_.inode, stored, removed);

    auto refreshed = co_await volume_.refresh(directory_);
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
    context.results().setReadOnly(volume_.readOnly || directory_.readOnly);
    context.results().setInode(directory_.inode);
    context.results().setChanges(directory_.changes.count());
    context.reply();
    co_return;
  }

  base::rpc::Handled watch(WatchContext context) override {
    if (!available(context)) {
      co_return;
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

  // The caller's channel closed. Its parked watches are resumed so that their frames finish rather
  // than waiting for a change nobody will be told about.
  void end() {
    ended_ = true;
    directory_.changes.release(this);
  }

  base::rpc::Handled openDirectory(OpenDirectoryContext context) override {
    if (!available(context)) {
      co_return;
    }
    std::string wanted = context.params().getName().cStr();
    const auto *entry = findEntry(directory_.entries, wanted.c_str(), true);
    if (!entry) {
      // The same distinction open() makes, the other way round: a name that is a link is not a
      // directory, and saying so is what lets a walk follow it rather than stop.
      const auto *other = findEntry(directory_.entries, wanted.c_str(), false);
      context.fail((other && other->symlink()) ? SystemCallError::kInvalid
                                               : SystemCallError::kNotFound);
      co_return;
    }

    auto *opened = co_await volume_.openDirectory(entry->inode, entry->modified, entry->readOnly);
    if (!opened) {
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    context.handles.directory = volume_.serveDirectory(*opened);
    context.reply();
    co_return;
  }

  base::rpc::Handled readLink(ReadLinkContext context) override {
    if (!available(context)) {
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

    // Copied before the format call yields. A concurrent directory change may refresh the entry
    // vector while the target is being read, but it does not change what this request found.
    auto inode = entry->inode;
    auto modified = entry->modified;
    auto readOnly = entry->readOnly;

    std::string target;
    if (!co_await volume_.format->readLink(*volume_.reader, inode, target)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    context.results().setTarget(target.c_str());
    context.results().setModified(modified);
    context.results().setReadOnly(volume_.readOnly || readOnly);
    context.results().setInode(inode);
    context.reply();
    co_return;
  }

  base::rpc::Handled list(ListContext context) override {
    if (!available(context)) {
      co_return;
    }
    if (!listEntries(context.results(), directory_.entries, context.params().getCursor(),
                     volume_.readOnly)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    context.reply();
    co_return;
  }

private:
  template <typename Context> bool available(Context &context) const {
    if (volume_.active) {
      return true;
    }

    context.fail(SystemCallError::kCanceled);
    return false;
  }

  Volume::State &volume_;
  Volume::State::Directory &directory_;
  bool ended_ = false;
};

// A file, which is its pages and their length.
class FileService : public rpc::File::Service {
public:
  FileService(Volume::State &volume, size_t index) : volume_(volume), index_(index) {}

  base::rpc::Handled info(InfoContext context) override {
    if (!available(context)) {
      co_return;
    }
    auto &file = *volume_.files[index_];

    context.results().setSize(file.size);
    context.results().setModified(file.modified);
    context.results().setReadOnly(volume_.readOnly || file.readOnly);
    context.results().setInode(file.inode);
    context.results().setExecutable(file.executable);
    context.reply();
    co_return;
  }

  base::rpc::Handled map(MapContext context) override {
    if (!available(context)) {
      co_return;
    }
    auto &file = *volume_.files[index_];

    // The handle moves when it is sent, and this pageset is the cache: what goes out is a duplicate
    // every opener of this file is handed, which is what makes them share the pages rather than
    // each getting a copy.
    //
    // Write only where the volume allows it and the file does not forbid it. That is the outermost
    // of the checks on a read-only mount and the one that cannot be got round: a page arrives
    // read-only whatever the window says, and without this right the kernel refuses to place a
    // writable window at all -- so a mistake in the paths below cannot reach the disk.
    auto rights = PagesetRights::kDuplicate | PagesetRights::kTransfer | PagesetRights::kRead |
                  PagesetRights::kExecute;
    if (!volume_.readOnly && !file.readOnly) {
      rights = rights | PagesetRights::kWrite;
    }

    auto shared = file.pages.duplicate(rights);

    context.handles.pages = shared.handle();
    shared.release();

    context.results().setOffset(0);
    context.results().setSize(file.size);
    context.results().setModified(file.modified);
    context.results().setReadOnly(volume_.readOnly || file.readOnly);
    context.results().setInode(file.inode);
    context.results().setExecutable(file.executable);
    context.reply();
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

    if (!co_await volume_.format->commit(*volume_.reader)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    // And then the device, because this is what fsync() reaches and fsync() promises the bytes are
    // on the medium -- not that a driver has accepted them. Without it the call returns as soon as
    // the writes were acknowledged, which is a promise the device has not made.
    if (!co_await volume_.reader->flush()) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled setSize(SetSizeContext context) override {
    if (!available(context)) {
      co_return;
    }
    auto &file = *volume_.files[index_];
    if (volume_.readOnly || file.readOnly) {
      context.fail(SystemCallError::kAccess);
      co_return;
    }

    if (!co_await volume_.resize(index_, context.params().getSize())) {
      context.fail(SystemCallError::kNoMemory);
      co_return;
    }

    if (!file.stale) {
      volume_.changed(file.parent, file.name, ::ChangeKind::CHANGED);
    }

    context.results().setSize(volume_.files[index_]->size);
    context.reply();
    co_return;
  }

private:
  template <typename Context> bool available(Context &context) const {
    if (volume_.active) {
      return true;
    }

    context.fail(SystemCallError::kCanceled);
    return false;
  }

  Volume::State &volume_;
  size_t index_;
};

// The entry rather than its parts, now that what a file knows about itself is more than a length
// and all of it comes from the same place.
size_t Volume::State::openFile(Inode parent, const Entry &entry) {
  for (size_t index = 0; index < files.size(); ++index) {
    const auto &known = *files[index];

    // The same number, or the same record. The second is what a format whose numbers are not always
    // there needs: FAT calls a file by its first block, and a file that has none -- one of no
    // length
    // -- has nothing to be called, so every empty file on a volume would otherwise be one file.
    if (known.stale) {
      continue;
    }

    if ((entry.inode && (known.inode == entry.inode)) ||
        ((known.parent == parent) && (known.name == entry.name))) {
      return index;
    }
  }

  auto size = entry.size;
  auto file = std::make_unique<File>();
  file->inode = entry.inode;
  file->size = size;
  file->modified = entry.modified;
  file->readOnly = entry.readOnly;
  file->executable = entry.executable;
  file->compressed = entry.compressed;
  file->parent = parent;
  file->name = entry.name;

  // At least one page, so that a file of no length is still something a caller can map and be given
  // nothing rather than having to find out there is no pageset. The bytes past `size` in the last
  // page read as zero, which is what fill() below is careful about.
  file->extent = size ? roundUp(size, kPageSize) : kPageSize;

  // The key is the index, which is what a request packet carries back and what makes finding the
  // file it is about an array lookup rather than a search.
  file->pages = pager.createPageset(files.size(), file->extent);
  files.push_back(std::move(file));
  return files.size() - 1;
}

void Volume::State::record(File &file, const Entry &updated) {
  file.inode = updated.inode;
  file.size = updated.size;
  file.modified = updated.modified;

  for (auto &directory : directories) {
    if (directory->inode != file.parent) {
      continue;
    }

    for (auto &entry : directory->entries) {
      if (entry.name == file.name) {
        entry.inode = updated.inode;
        entry.size = updated.size;
        entry.modified = updated.modified;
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

void Volume::State::forget(Inode parent, const std::string &name, Inode removed) {
  // The blocks it occupied are the volume's once more, so what was waiting to be written would go
  // over whatever takes them next -- and the number it was known by is one the next thing made can
  // be given.
  for (auto &file : files) {
    if (((file->parent == parent) && (file->name == name)) || (file->parent == removed)) {
      file->granted.clear();
      file->stale = true;
    }
  }

  // Everything that was in it, too, for a directory: what it held has gone with it, and those
  // entries are known by numbers that are free again.
  for (auto &held : directories) {
    if (held->inode == removed) {
      held->stale = true;
      held->changes.wake();
    }
  }
}

uint64_t Volume::State::now() const {
  uint64_t seconds = 0;
  uint64_t nanoseconds = 0;
  if (base::clockGet(kSystemCallClockRealtime, &seconds, &nanoseconds) !=
      SystemCallError::kSuccess) {
    return 0;
  }

  return seconds;
}

base::Async<bool> Volume::State::refresh(Directory &directory) {
  std::vector<Entry> entries;
  if (!co_await format->list(*reader, directory.inode, entries)) {
    co_return false;
  }

  directory.entries = std::move(entries);

  // What a file knows about itself comes from its parent's entry, so a file this directory holds
  // has just learned its length and its first block may have moved.
  for (auto &file : files) {
    if (file->parent != directory.inode) {
      continue;
    }

    for (const auto &entry : directory.entries) {
      if (entry.name == file->name) {
        file->inode = entry.inode;
        file->size = entry.size;
        file->modified = entry.modified;
        file->readOnly = entry.readOnly;
        break;
      }
    }
  }

  co_return true;
}

// The metadata defaults because the root is opened without an entry to take it from -- see the
// note on Directory.info in services/filesystem.capnp.
base::Async<Volume::State::Directory *> Volume::State::openDirectory(Inode inode, uint64_t modified,
                                                                     bool readOnly) {
  for (auto &directory : directories) {
    if (!directory->stale && (directory->inode == inode)) {
      co_return directory.get();
    }
  }

  auto directory = std::make_unique<Directory>();
  directory->inode = inode;
  directory->modified = modified;
  directory->readOnly = readOnly;
  if (!co_await format->list(*reader, inode, directory->entries)) {
    co_return nullptr;
  }

  // Another request may have opened the same directory while this one was listing it. There has to
  // be one record per directory: a change made through one record is not in another's entries, and
  // is not reported to another's watchers.
  for (auto &existing : directories) {
    if (!existing->stale && (existing->inode == inode)) {
      co_return existing.get();
    }
  }

  directories.push_back(std::move(directory));
  co_return directories.back().get();
}

ChannelHandle Volume::State::serveDirectory(Directory &directory) {
  auto service = std::make_unique<DirectoryService>(*this, directory);
  auto pair = base::Channel::create();

  auto server = std::make_unique<rpc::Directory::Server>(executor, pair.second.handle(), *service);
  server->onEnded([](void *state) { static_cast<DirectoryService *>(state)->end(); },
                  service.get());
  server->start();

  directoryServices.push_back(std::move(service));
  directoryServers.push_back(std::move(server));
  held.push_back(std::move(pair.second));
  return pair.first.release();
}

ChannelHandle Volume::State::serveFile(size_t index) {
  auto service = std::make_unique<FileService>(*this, index);
  auto pair = base::Channel::create();

  auto server = std::make_unique<rpc::File::Server>(executor, pair.second.handle(), *service);
  server->start();

  fileServices.push_back(std::move(service));
  fileServers.push_back(std::move(server));
  held.push_back(std::move(pair.second));
  return pair.first.release();
}

base::Task Volume::State::serve() {
  while (active) {
    PortPacket packets[8];
    size_t count = sizeof(packets) / sizeof(packets[0]);

    auto status = base::portWait(port.handle(), packets, &count, 0);
    if (status == SystemCallError::kNotReady) {
      // A port is a counting source, so this binding repeats and the wait can be made again.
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

      // Spawned rather than awaited here, so that a request whose disk read is in flight does not
      // stop the next one from starting. The pages a request claimed are its own, so two of these
      // never fill the same page.
      auto key = static_cast<size_t>(packet.key);
      if (packet.pager.command == PagerCommand::kWrite) {
        executor.spawn(permit(key, packet.pager.offset, packet.pager.length));
      } else {
        executor.spawn(fill(key, packet.pager.offset, packet.pager.length));
      }
    }
  }
}

base::Task Volume::State::fill(size_t index, uint64_t offset, uint64_t length) {
  // What a page fault on a mapped file costs, from the pager request arriving to the pages being
  // supplied. Everything the block and pager categories show sits underneath this one.
  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kFs, "fill");
  base::traceCounter(desktop::TraceCategory::kFs, "fillBytes", length);

  if (!active) {
    co_return;
  }

  auto &file = *files[index];
  auto blockSize = reader->blockSize();

  // A buffer of this volume's, filled here and then handed to the kernel as the pages of the file.
  // Its own pool rather than the one the format reads through, because filling a page asks the
  // format where the bytes are and that read must not be waiting for a buffer this one is holding.
  auto scratch = co_await reader->claim();
  auto ok = static_cast<bool>(scratch);

  if (ok && active) {
    // Everything the reads below do not cover: a hole, a short file, the slack at the end of the
    // last cluster. What map() promises is that the bytes past the file's length read as zero, and
    // a volume does not clear that slack, so this is where the promise is kept.
    memset(scratch.data(), 0, length);
  }

  // A file whose bytes are not on the volume in the shape the file has them. There is no location
  // to ask for, so the format produces them into the buffer instead -- which is the one thing a
  // format does that is not saying where something is, and is why it is a second entry point rather
  // than a stranger answer from the first. See services/files.md.
  if (ok && file.compressed) {
    ok = co_await format->fetch(*reader, file.inode, offset, length, scratch.data());
  } else if (ok) {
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

      // Whole blocks, because that is what the device moves, and the run began on a page boundary
      // so it began on a block boundary too.
      auto blocks = static_cast<uint32_t>(want / blockSize);
      if (!blocks) {
        ok = false;
        break;
      }

      // A hole, which a format says by naming no block. The bytes are zero and there is nothing on
      // the volume to read them from, so this is a skip over a buffer that is already zeroed.
      //
      // It has to be a skip rather than the end of the loop: what follows a hole in a sparse file
      // is not another hole, and stopping here would deliver the rest of the run as zeroes however
      // real it is. A format with no holes never reaches this, which is why nothing did before one
      // had them.
      if (!where.block) {
        done += uint64_t{blocks} * blockSize;
        continue;
      }

      if (!co_await reader->readInto(where.block, blocks, scratch.pages(), done)) {
        ok = false;
        break;
      }

      done += uint64_t{blocks} * blockSize;
    }
  }

  // The tail again, because the last block read carries whatever the volume holds after the file's
  // last byte.
  if (ok && (file.size > offset)) {
    auto tail = file.size - offset;
    if (tail < length) {
      memset(scratch.data() + tail, 0, length - tail);
    }
  }

  if (ok) {
    ok = base::pagerSupplyPages(pager.handle(), file.pages.handle(), offset,
                                scratch.pages().handle(), 0, length) == SystemCallError::kSuccess;
  }

  if (!ok || !active) {
    // Permanent, and every faulter waiting on the run is told. A page that could not be read is not
    // a page that will read next time: what failed is the volume, and saying so is better than
    // leaving a program blocked on a request nothing is going to answer.
    desktop::base::logError("Reading %llu bytes at %llu of a file failed.",
                            static_cast<unsigned long long>(length),
                            static_cast<unsigned long long>(offset));
    base::pagerFailPages(
        pager.handle(), file.pages.handle(), offset, length,
        static_cast<long>(active ? SystemCallError::kUnexpected : SystemCallError::kCanceled));
  }

  co_return;
}

base::Task Volume::State::permit(size_t index, uint64_t offset, uint64_t length) {
  auto &file = *files[index];
  auto allowed = false;

  if (active && !readOnly && !file.readOnly) {
    // Where the bytes will go, found before the write is allowed rather than after it is written.
    // A volume with no room says so here, which is a write that fails at the instruction that made
    // it rather than a file that quietly loses its last page.
    Entry updated;
    if (co_await format->allocate(*reader, file.parent, file.name, offset, length, now(),
                                  updated)) {
      record(file, updated);
      allowed = true;
    }
  }

  if (!allowed) {
    desktop::base::logWarning("Writing %llu bytes at %llu of a file was refused.",
                              static_cast<unsigned long long>(length),
                              static_cast<unsigned long long>(offset));
    base::pagerRefuseWrites(pager.handle(), file.pages.handle(), offset, length,
                            static_cast<long>(!active ? SystemCallError::kCanceled
                                              : readOnly || file.readOnly
                                                  ? SystemCallError::kAccess
                                                  : SystemCallError::kNoMemory));
    co_return;
  }

  // Remembered before the grant, so that a flush racing the writer that is about to start finds the
  // run rather than missing it. Collecting a page that is not dirty costs a look at its slot.
  file.granted.push_back(File::Granted{offset, length});

  // And the timer starts here rather than at mount, so that a volume nothing has written to never
  // wakes up looking for something to write.
  if (!flushing) {
    flushing = true;
    executor.spawn(flusher());
  }

  if (base::pagerAllowWrites(pager.handle(), file.pages.handle(), offset, length) !=
      SystemCallError::kSuccess) {
    desktop::base::logError("Allowing a write of %llu bytes at %llu failed.",
                            static_cast<unsigned long long>(length),
                            static_cast<unsigned long long>(offset));
  }

  co_return;
}

base::Async<bool> Volume::State::writeBack(size_t index) {
  if (!active) {
    co_return false;
  }

  auto &file = *files[index];
  if (file.granted.empty()) {
    co_return true;
  }

  // Taken rather than read, so that a write arriving while this runs is granted afresh and lands in
  // the next flush rather than being dropped by this one.
  auto runs = std::move(file.granted);
  file.granted.clear();

  auto scratch = co_await reader->claim();
  if (!scratch) {
    co_return false;
  }

  auto blockSize = reader->blockSize();
  auto ok = true;
  auto wrote = false;

  // As far as the last page the file reaches into, and no further.
  //
  // Not the file's length rounded to a device block, which is what this was: a format whose own
  // blocks are larger than the device's cannot be handed part of one to write, because the checksum
  // it keeps of a block covers the whole of it. So the offer is the whole page and what the format
  // will take of it is the format's to say -- which it says by how much extent() answers with, and
  // a format that stops at its own last byte is handled below.
  auto limit = ((file.size + kPageSize - 1) / kPageSize) * kPageSize;

  for (const auto &run : runs) {
    for (uint64_t done = 0; done < run.length;) {
      auto at = run.offset + done;
      if (at >= limit) {
        break;
      }

      auto want = run.length - done;
      if (want > reader->bufferSize()) {
        want = reader->bufferSize();
      }

      // What the kernel actually has, which is a subset of what was granted: a page written to and
      // then collected by an earlier flush is clean, and a page reclaimed since is not there at
      // all. The answer is a bit per page saying which of them came back.
      uint64_t dirty = 0;
      if (base::pagerCollectPages(pager.handle(), file.pages.handle(), at, scratch.pages().handle(),
                                  want, &dirty) != SystemCallError::kSuccess) {
        ok = false;
        break;
      }

      if (!dirty) {
        done += want;
        continue;
      }

      wrote = true;
      auto pages = want / kPageSize;
      for (uint64_t page = 0; page < pages;) {
        if (!(dirty & (uint64_t{1} << page))) {
          ++page;
          continue;
        }

        // A run of pages that all came back, written as one transfer rather than one apiece.
        uint64_t run2 = 1;
        while ((page + run2 < pages) && (dirty & (uint64_t{1} << (page + run2)))) {
          ++run2;
        }

        auto from = at + page * kPageSize;
        auto bytes = run2 * kPageSize;
        if (from >= limit) {
          break;
        }

        if (from + bytes > limit) {
          bytes = limit - from;
        }

        for (uint64_t moved = 0; moved < bytes;) {
          auto where = co_await format->extent(*reader, file.inode, from + moved);

          // Nothing more here. Past the file's own last byte that is the format declining the slack
          // at the end of the page rather than losing anything -- a format whose blocks are the
          // device's stops there, and nothing was written into that slack to lose. Short of it,
          // there was somewhere for these bytes to go and now there is not.
          if (!where.length) {
            ok = ok && ((from + moved) >= file.size);
            break;
          }

          // No block is a failure and not a hole. Every page being written back was granted by
          // allocate(), which is what finds it somewhere to go, so a hole at this point means the
          // format promised room it did not then provide -- and writing to block zero would be
          // writing over the superblock.
          if (!where.block) {
            ok = false;
            break;
          }

          auto chunk = bytes - moved;
          if (where.length < chunk) {
            chunk = where.length;
          }

          auto blocks = static_cast<uint32_t>(chunk / blockSize);
          if (!blocks) {
            ok = false;
            break;
          }

          // The format is told what these bytes are before they go down, because a format whose
          // pointers carry a checksum of what they point at cannot compute one for bytes it never
          // saw. It still decides neither where they go nor when.
          auto length = uint64_t{blocks} * blockSize;
          if (!co_await format->wrote(*reader, file.inode, from + moved,
                                      scratch.data() + page * kPageSize + moved, length)) {
            ok = false;
            break;
          }

          if (!co_await reader->writeFrom(where.block, blocks, scratch.pages(),
                                          page * kPageSize + moved)) {
            ok = false;
            break;
          }

          moved += uint64_t{blocks} * blockSize;
        }

        if (!ok) {
          break;
        }

        page += run2;
      }

      if (!ok) {
        break;
      }

      done += want;
    }

    if (!ok) {
      break;
    }
  }

  if (!ok) {
    desktop::base::logError("Writing a file back to its volume failed.");
  }

  // Reported here rather than when the write was granted, which is before the bytes are written.
  // What was collected is in the cache every reader maps, so a watcher woken now reads it.
  if (wrote && !file.stale) {
    changed(file.parent, file.name, ::ChangeKind::CHANGED);
  }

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

  // The bytes are on their way; what the format changed about where they live is not. A format
  // that publishes a new tree rather than overwriting an old one does all of its writing here, and
  // the barriers it needs inside that are its own.
  ok = (co_await format->commit(*reader)) && ok;

  // Once, after all of them, rather than once per file: a barrier is a property of the device and
  // not of a file, so asking per file would be the same wait repeated for every file on the volume.
  co_return (co_await reader->flush()) && ok;
}

base::Task Volume::State::flusher() {
  while (active) {
    // Rearmed each time round rather than left running, because what this waits for is a quiet
    // moment after the last flush rather than a drumbeat: a volume nothing is writing to should
    // cost one wakeup every five seconds that finds nothing to do, and one that is busy should not
    // have deadlines piling up behind a writeback that is still going.
    flushTimer.set(kSystemCallTimerRelative, kFlushInterval, kFlushInterval / 2);
    co_await base::Awaitable(executor, flushTimer.handle());
    if (active) {
      (void)co_await flushEverything();
    }
  }
}

base::Async<bool> Volume::State::resize(size_t index, uint64_t size) {
  auto &file = *files[index];

  // Everything written already, because shrinking gives blocks back and a page collected afterwards
  // would be written to blocks that are no longer this file's.
  if (!co_await writeBack(index)) {
    co_return false;
  }

  Entry updated;
  if (!co_await format->truncate(*reader, file.parent, file.name, size, now(), updated)) {
    co_return false;
  }

  auto before = file.size;
  record(file, updated);

  // What the file no longer has is thrown away rather than kept. The pages are still there and know
  // nothing about a length, so a file cut short and grown again would read back what it held before
  // -- and what it held is bytes that are not its any more.
  //
  // From the page the new length ends in, because that page is half the file and half slack: the
  // slack has to read as zeroes and what is in it now is the old contents.
  if ((size < before) && file.extent) {
    auto from = roundDown(size, kPageSize);
    if (from < file.extent) {
      base::pagerDiscardPages(pager.handle(), file.pages.handle(), from,
                              static_cast<size_t>(file.extent - from));
    }
  }

  // The pages grow with the file but never shrink with it: a mapping keeps the window it was given,
  // so a pageset that got smaller would be addresses inside somebody's window that no longer
  // resolve. A file that got shorter is a shorter length over the pages it already had.
  auto wanted = size ? roundUp(size, kPageSize) : kPageSize;
  if (wanted > file.extent) {
    try {
      file.pages.resize(static_cast<size_t>(wanted));
      file.extent = wanted;
    } catch (...) {
      co_return false;
    }
  }

  co_return true;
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

const char *Volume::format() const { return state_->format->name(); }

base::Async<bool> Volume::space(Space &into) {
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

  // What the device allows and what the volume itself allows, which is as much as this can ever be.
  // What a particular mount wants is narrower or the same, and it says so with restrict().
  //
  // After the probe rather than before it, because whether a volume refuses to be written to can be
  // something the format reads off the volume -- a sealed one does.
  state_->readOnly = state_->reader->readOnly() || state_->format->readOnly();

  if (!co_await state_->openDirectory(state_->format->root())) {
    co_return false;
  }

  // Only once the volume is readable, so that a pager exists exactly when there is something for it
  // to answer about.
  state_->executor.spawn(state_->serve());

  co_return true;
}

ChannelHandle Volume::serveRoot() {
  for (auto &directory : state_->directories) {
    if (directory->inode == state_->format->root()) {
      return state_->serveDirectory(*directory);
    }
  }

  return ChannelHandle();
}

base::Async<bool> Volume::flush() {
  // Nothing a read-only volume holds can be dirty, and asking its device for a barrier it does not
  // need would turn a stop into a wait.
  if (state_->readOnly) {
    co_return true;
  }

  co_return co_await state_->flushEverything();
}

base::Async<bool> Volume::snapshot(const std::string &name) {
  if (state_->readOnly) {
    co_return false;
  }

  // Everything that has been written through a mapping goes down first, so that what is kept is
  // what a reader would see rather than what the volume happens to have caught up with.
  if (!co_await state_->flushEverything()) {
    co_return false;
  }

  co_return co_await state_->format->snapshot(*state_->reader, name, state_->now());
}

base::Async<bool> Volume::listSnapshots(std::vector<std::string> &into) {
  co_return co_await state_->format->listSnapshots(*state_->reader, into);
}

base::Async<bool> Volume::forgetSnapshot(const std::string &name) {
  if (state_->readOnly) {
    co_return false;
  }

  if (!co_await state_->flushEverything()) {
    co_return false;
  }

  // The cached directories describe the tree the sweep is about to rebuild the accounting for.
  // Nothing they hold moves, but a listing read across the sweep would be read out of blocks the
  // sweep is deciding about, so it is done with nothing outstanding.
  co_return co_await state_->format->forgetSnapshot(*state_->reader, name);
}

void Volume::detach() {
  if (!state_->active) {
    return;
  }

  state_->active = false;
  state_->readOnly = true;
  state_->flushTimer.cancel();
  state_->flushTimer = {};

  for (auto &file : state_->files) {
    file->granted.clear();
    file->stale = true;
    if (file->extent) {
      (void)base::pagerDiscardPages(state_->pager.handle(), file->pages.handle(), 0,
                                    static_cast<size_t>(file->extent));
    }
    (void)base::pagerDetachPageset(state_->pager.handle(), file->pages.handle());
  }

  for (auto &directory : state_->directories) {
    directory->stale = true;
    directory->changes.wake();
  }

  state_->reader->cancel();
}
} // namespace desktop::filesystem
