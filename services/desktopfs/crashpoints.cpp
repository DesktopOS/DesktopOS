/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs's crash points
 *   Desktop Core Program
 **********************************************************/
#include "desktopformat.h"

#include <algorithm>
#include <base-cpp/host.h>
#include <filesystem/memorydevice.h>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

// What a desktopfs volume holds wherever it stops, on the build machine. See
// fuzzing.md#desktopfs-crash-points.
//
// Each workload is a short random sequence of what programs ask of a volume, which this drives
// DesktopFormat through as library/filesystem/volume.cpp does, over a MemoryDevice recording every
// write, flush and discard. Every prefix of that record is then a volume stopped there, and so is
// every subset of the writes since the last flush, which a device may make durable in any order.
// Each is mounted, read whole, and held against what the workload's commits and fsyncs promised;
// mounted again with nothing committed, as a stop during the first mount leaves it; committed and
// mounted again; and repaired, which must find nothing to do. A workload stops and mounts its own
// volume again too, and goes on.
//
//   desktopfs-crashpoints [--seed N | --random] [--workloads N] [--operations N] [--subsets N]
//                         [--only STATE] [--keep DIRECTORY] [--verbose]
//                         [--send | --grow | --sparse | --full]
//
// Workload k uses seed N + k, and `--seed N+k --workloads 1` repeats it alone; `--only` checks one
// of its stopped volumes, numbered as a failure reports, with the format's log shown. `--send`
// checks streams sent and received instead, `--grow` a workload's volume growing to fill a larger
// device, `--sparse` files far longer than the volume, and `--full` a volume with little room left.
using namespace desktop;
using namespace desktop::filesystem;

namespace desktop::filesystem {
// The background scrub asks the power service; there is none here, and nothing scrubs.
base::Async<bool> DesktopFormat::onMains(Reader &reader) {
  (void)reader;
  co_return true;
}
} // namespace desktop::filesystem

namespace {

constexpr uint32_t kBlock = desktopfs::kBlockSize;
constexpr uint64_t kPage = 4096;
constexpr uint64_t kVolumeBlocks = 2048;

using Bytes = std::vector<uint8_t>;
using Shared = std::shared_ptr<const Bytes>;

Shared Empty() {
  static auto empty = std::make_shared<const Bytes>();
  return empty;
}

struct Options {
  uint64_t seed = 1;
  uint64_t workloads = 4;
  uint64_t operations = 40;
  uint64_t subsets = 8;
  int64_t only = -1;
  bool send = false;
  bool grow = false;
  bool sparse = false;
  bool full = false;
  std::string keep;
  bool verbose = false;
};

// The log lines of whatever ran since the last clear(), shown when a check fails.
struct Log {
  std::vector<std::string> lines;
  bool echo = false;

  static void sink(const char *level, const char *line, void *context) {
    auto &log = *static_cast<Log *>(context);
    log.lines.push_back(std::string(level) + ": " + line);
    if (log.echo) {
      fprintf(stderr, "  %s: %s\n", level, line);
    }
  }
};

Log TheLog;

// An operation that suspended and was never resumed, which nothing here can resume: the device
// answers at once and nothing else waits.
struct Stuck {};

template <typename T> T finish(base::Executor &executor, base::Async<T> &&async) {
  if (!async.await_ready()) {
    executor.drain();
  }
  if (!async.await_ready()) {
    throw Stuck();
  }
  return async.wait();
}

// The same, for an operation that answers why it failed.
bool succeeds(base::Executor &executor, base::Async<SystemCallError> &&async) {
  return finish(executor, std::move(async)) == SystemCallError::kSuccess;
}

// A volume's contents as the model has them: every name, by path, with the object it names and
// whether that is a directory, and each file's bytes.
struct State {
  std::map<std::string, std::pair<uint64_t, bool>> names;
  std::map<uint64_t, Shared> contents;

  bool operator==(const State &other) const {
    if (names != other.names || contents.size() != other.contents.size()) {
      return false;
    }
    for (const auto &[object, bytes] : contents) {
      auto found = other.contents.find(object);
      if ((found == other.contents.end()) || (*found->second != *bytes)) {
        return false;
      }
    }
    return true;
  }
};

void addState(std::vector<State> &into, State state) {
  if (std::find(into.begin(), into.end(), state) == into.end()) {
    into.push_back(std::move(state));
  }
}

// What a volume read back holds: every name with its inode and whether it is a directory, and each
// file's bytes.
struct Walked {
  std::map<std::string, std::pair<Inode, bool>> names;
  std::map<std::string, Bytes> contents;

  // Each name's mode, time and length, as listed.
  std::map<std::string, std::tuple<uint16_t, uint64_t, uint64_t>> attributes;

  bool operator==(const Walked &other) const = default;
};

// A format mounted over a device.
struct Mounted {
  explicit Mounted(MemoryDevice &device) : reader(executor, device.handle()) {}

  base::Executor executor;
  Reader reader;
  DesktopFormat format;

  // The key of generation 1, which a volume encrypted under it is unlocked with.
  const uint8_t *key = nullptr;

  bool mount() {
    if (!finish(executor, reader.describe()) || !finish(executor, format.probe(reader))) {
      return false;
    }
    if (format.locked() &&
        (!key ||
         !finish(executor,
                 format.unlock(reader, 1, key, desktop::filesystem::desktopfs::kCipherKeySize)))) {
      return false;
    }
    return finish(executor, format.verify(reader));
  }

  bool read(Inode file, uint64_t size, Bytes &into) { return readAt(file, 0, size, into); }

  // How many of a file's blocks are not holes, as extent() places them.
  uint64_t held(Inode file, uint64_t size) {
    uint64_t count = 0;
    for (uint64_t offset = 0; offset < size;) {
      auto where = finish(executor, format.extent(reader, file, offset));
      if (!where.length) {
        break;
      }
      auto blocks = std::max<uint64_t>(1, std::min(where.length, size - offset) / kBlock);
      count += where.block ? blocks : 0;
      offset += blocks * kBlock;
    }
    return count;
  }

  // `size` bytes of a file from `from`, a multiple of a block.
  bool readAt(Inode file, uint64_t from, uint64_t size, Bytes &into) {
    into.assign(size, 0);
    for (uint64_t offset = 0; offset < size;) {
      auto buffer = finish(executor, reader.claim());
      auto length = std::min<uint64_t>(buffer.size(), size - offset);
      std::vector<Reader::Segment> segments;
      for (uint64_t done = 0; done < length;) {
        auto where = finish(executor, format.extent(reader, file, from + offset + done));
        if (!where.length) {
          break;
        }
        auto blocks = static_cast<uint32_t>(std::min(where.length, length - done) / kBlock);
        if (!blocks) {
          blocks = 1;
        }
        if (where.block) {
          segments.push_back({where.block, blocks, done, where.key});
        } else {
          memset(buffer.data() + done, 0, uint64_t{blocks} * kBlock);
        }
        done += uint64_t{blocks} * kBlock;
      }
      if (!segments.empty() && (!finish(executor, reader.readSegments(segments, buffer)) ||
                                !finish(executor, format.checkRead(reader, file, from + offset,
                                                                   segments, buffer.data())))) {
        return false;
      }
      memcpy(into.data() + offset, buffer.data(), length);
      offset += length;
    }
    return true;
  }

  bool walk(Inode directory, const std::string &path, Walked &into, std::string &why) {
    std::vector<Entry> entries;
    if (!succeeds(executor, format.list(reader, directory, entries))) {
      why = "listing " + (path.empty() ? std::string("/") : path) + " failed";
      return false;
    }
    for (const auto &entry : entries) {
      auto named = path + "/" + entry.name;
      into.names[named] = {entry.inode, entry.directory()};
      into.attributes[named] = {entry.mode, entry.modified, entry.directory() ? 0 : entry.size};
      if (entry.directory()) {
        if (!walk(entry.inode, named, into, why)) {
          return false;
        }
        continue;
      }
      Bytes bytes;
      if (!read(entry.inode, entry.size, bytes)) {
        why = "reading " + named + " failed";
        return false;
      }
      into.contents[named] = std::move(bytes);

      // What the entry says the file takes is the blocks it holds.
      if (entry.allocated != held(entry.inode, entry.size) * kBlock) {
        why = named + " was listed as taking " + std::to_string(entry.allocated) + " bytes, not " +
              std::to_string(held(entry.inode, entry.size) * kBlock);
        return false;
      }
    }
    return true;
  }
};

// One call into the format, or the run of them one step of the library makes, and what the volume
// could hold if it stopped once the call returned.
struct Call {
  std::string what;

  // The device's requests the call made, [first, end) of its record.
  size_t first = 0;
  size_t end = 0;

  // Every state the volume may hold once the call returns, whichever way the format kept its
  // promises: usually one.
  std::vector<State> durable;

  // States it may hold as well while the call has yet to return.
  std::vector<State> during;
};

std::string describeDifference(const Walked &walked, const std::vector<State> &states) {
  std::string text;
  for (const auto &state : states) {
    std::set<std::string> expected, found;
    for (const auto &[path, named] : state.names) {
      expected.insert(path + (named.second ? "/" : ""));
    }
    for (const auto &[path, named] : walked.names) {
      found.insert(path + (named.second ? "/" : ""));
    }
    text += "    expected:";
    for (const auto &path : expected) {
      auto object = state.names.at(path.back() == '/' ? path.substr(0, path.size() - 1) : path);
      text += " " + path;
      if (!object.second) {
        text += "(" + std::to_string(state.contents.at(object.first)->size()) + ")";
        auto read = walked.contents.find(path);
        if ((read != walked.contents.end()) && (read->second != *state.contents.at(object.first))) {
          text += "[differs]";
        }
      }
    }
    text += "\n";
  }
  text += "    found:   ";
  for (const auto &[path, named] : walked.names) {
    text += " " + path + (named.second ? "/" : "");
    if (!named.second) {
      text += "(" + std::to_string(walked.contents.at(path).size()) + ")";
    }
  }
  return text + "\n";
}

bool matches(const Walked &walked, const State &state) {
  if (walked.names.size() != state.names.size()) {
    return false;
  }
  for (const auto &[path, named] : state.names) {
    auto found = walked.names.find(path);
    if ((found == walked.names.end()) || (found->second.second != named.second)) {
      return false;
    }
    if (!named.second && (walked.contents.at(path) != *state.contents.at(named.first))) {
      return false;
    }
  }
  return true;
}

// A program's use of a volume, as the library turns it into format calls, with the model of what
// the format holds and what it has made durable.
class Workload {
public:
  // `mounted` is the volume over `device`, which a restart replaces, unless `restarts` is false.
  Workload(std::unique_ptr<Mounted> &mounted, MemoryDevice &device, uint64_t seed,
           bool restarts = true)
      : mounted_(mounted), device_(device), random_(seed), restarts_(restarts) {
    objects_[0] = Object{.directory = true, .inode = mounted->format.root()};
    Call start;
    start.what = "the empty volume";
    start.durable.push_back(visible());
    calls_.push_back(std::move(start));
  }

  const std::vector<Call> &calls() const { return calls_; }
  const std::vector<std::string> &steps() const { return steps_; }

  // One random step. False if the format refused something the model says it should do.
  bool step() {
    for (;;) {
      auto pick = std::uniform_int_distribution<int>(0, 99)(random_);
      auto done = pick < 12   ? create(false)
                  : pick < 15 ? create(true)
                  : pick < 40 ? write()
                  : pick < 47 ? truncate()
                  : pick < 55 ? writeBackOne()
                  : pick < 61 ? rename()
                  : pick < 67 ? remove()
                  : pick < 70 ? releaseHeld()
                  : pick < 80 ? syncFile()
                  : pick < 84 ? syncDirectory()
                  : pick < 89 ? commit()
                  : pick < 91 ? discard()
                  : pick < 93 ? scrub()
                  : pick < 96 ? punch()
                  : pick < 98 ? restart()
                              : write();
      if (done != kSkipped) {
        return done == kDone;
      }
    }
  }

  // What failed, when step() returned false.
  const std::string &failure() const { return failure_; }

private:
  enum Outcome { kDone, kSkipped, kFailed };

  // How a call can change what is durable.
  enum class Kind { kOther, kSyncFile, kSyncDirectory, kCommit };

  struct Object {
    bool directory = false;
    Inode inode = 0;
    uint64_t parent = 0;
    std::string name;
    bool named = true;

    // A file's bytes: what the program wrote, and what the format holds of them, which writeback
    // brings up to date page by page.
    Bytes cache;
    Shared volume = Empty();

    // Pages given blocks to write by allocate and not yet written back, and pages written since.
    std::set<uint64_t> granted;
    std::set<uint64_t> dirty;
  };

  std::string pathOf(uint64_t id) const {
    std::string path;
    for (auto at = id; at; at = objects_.at(at).parent) {
      path = "/" + objects_.at(at).name + path;
    }
    return path;
  }

  Place placeOf(uint64_t id) const {
    const auto &object = objects_.at(id);
    if (!object.named) {
      return Place{0, "", object.inode};
    }
    return Place{objects_.at(object.parent).inode, object.name, object.inode};
  }

  // What the format holds now.
  State visible() const {
    State state;
    for (const auto &[id, object] : objects_) {
      if (!id || !reachable(id)) {
        continue;
      }
      state.names[pathOf(id)] = {id, object.directory};
      if (!object.directory) {
        state.contents[id] = object.volume;
      }
    }
    return state;
  }

  bool reachable(uint64_t id) const {
    for (auto at = id; at; at = objects_.at(at).parent) {
      if (!objects_.at(at).named) {
        return false;
      }
    }
    return true;
  }

  // `durable` with the names `names` has, and the contents the format has now of `synced`, which is
  // zero for none: what an intent log record makes durable. An object made since has nothing in it,
  // as a record making it leaves it.
  State renamed(const State &durable, const State &names, const State &now, uint64_t synced) const {
    State state;
    state.names = names.names;
    for (const auto &[path, named] : names.names) {
      if (named.second) {
        continue;
      }
      auto known = durable.contents.find(named.first);
      state.contents[named.first] = (named.first == synced) ? now.contents.at(named.first)
                                    : (known != durable.contents.end()) ? known->second
                                                                        : Empty();
    }
    return state;
  }

  // The names a record can make durable: every change to them since the checkpoint, up to the first
  // that no record says (a directory made, removed or renamed), after which the format commits
  // rather than write a record that names would have to follow, and writes a file's record alone.
  const State &recordable(const State &now) const { return broken_ ? atBreak_ : now; }

  // Notes a change to names that no record says, before it is made.
  void breaking() {
    if (!broken_) {
      atBreak_ = visible();
      broken_ = true;
    }
  }

  bool wroteCheckpoint(size_t first, size_t end) const {
    auto count = device_.blockCount();
    for (auto at = first; at < end; ++at) {
      const auto &event = device_.events()[at];
      if (event.kind != MemoryDevice::Kind::kWrite) {
        continue;
      }
      for (uint64_t slot = desktopfs::kCheckpointFirst;
           slot < desktopfs::kCheckpointFirst + desktopfs::kCheckpointCount; ++slot) {
        for (auto atEnd : {false, true}) {
          auto block = desktopfs::rootBlock(count, slot, atEnd);
          if ((block >= event.block) && (block < event.block + event.count)) {
            return true;
          }
        }
      }
    }
    return false;
  }

  // Records a call that began when the device's record was `first` long and the format held
  // `before`.
  void settle(std::string what, Kind kind, uint64_t object, size_t first, const State &before) {
    auto end = device_.events().size();
    auto now = visible();
    const auto &last = calls_.back().durable;
    std::vector<State> durable;
    std::vector<State> during;

    auto flushed = std::any_of(
        device_.events().begin() + static_cast<ptrdiff_t>(first), device_.events().end(),
        [](const MemoryDevice::Event &event) { return event.kind == MemoryDevice::Kind::kFlush; });

    if (kind == Kind::kCommit) {
      addState(durable, now);
      broken_ = false;
    } else if (wroteCheckpoint(first, end)) {
      // A commit the call made, which published the volume as it was when it started: before the
      // call, or part way through.
      addState(durable, before);
      addState(durable, now);
      if (kind == Kind::kSyncDirectory) {
        // A directory's fsync commits after writing a record if that did not say every change to
        // the directory, as it does not say what replay made of it.
        for (const auto &state : last) {
          addState(during, renamed(state, recordable(now), now, 0));
        }
      }
      broken_ = false;
    } else if ((kind == Kind::kSyncFile) && (first == end)) {
      // A file the format found durable already, which promises its contents and nothing of
      // anyone's names: desktopfs keeps names in directories (Format::sync).
      for (auto state : last) {
        if (state.contents.count(object)) {
          state.contents[object] = now.contents.at(object);
        }
        addState(durable, std::move(state));
      }
    } else if (kind == Kind::kSyncFile) {
      // A record in the intent log, written after every change to names since the checkpoint that
      // a record says.
      for (const auto &state : last) {
        addState(durable, renamed(state, recordable(now), now, object));
      }
    } else if ((kind == Kind::kSyncDirectory) && (first == end)) {
      durable = last;
    } else if (kind == Kind::kSyncDirectory) {
      for (const auto &state : last) {
        addState(durable, renamed(state, recordable(now), now, 0));
      }
    } else {
      durable = last;
      if (flushed) {
        for (const auto &state : last) {
          addState(durable, renamed(state, recordable(now), now, 0));
        }
      }
    }

    calls_.push_back(Call{std::move(what), first, end, std::move(durable), std::move(during)});
  }

  // Runs `body`, a run of format calls, and records it as one call. False and a failure if it
  // returned false.
  template <typename Body>
  bool call(const std::string &what, Kind kind, uint64_t object, Body body) {
    auto first = device_.events().size();
    auto before = visible();
    auto ok = body();
    mounted_->executor.drain();
    settle(what, kind, object, first, before);
    if (!ok) {
      failure_ = what + " failed";
    }
    return ok;
  }

  uint64_t now() { return ++clock_; }

  template <typename T> T run(base::Async<T> &&async) {
    return finish(mounted_->executor, std::move(async));
  }

  bool succeeds(base::Async<SystemCallError> &&async) {
    return run(std::move(async)) == SystemCallError::kSuccess;
  }

  std::vector<uint64_t> pick(bool directories, bool files, bool held = false) const {
    std::vector<uint64_t> found;
    for (const auto &[id, object] : objects_) {
      if (held ? (!object.named && !object.directory)
               : ((id || directories) && reachable(id) &&
                  (object.directory ? directories : files))) {
        found.push_back(id);
      }
    }
    return found;
  }

  template <typename T> T any(const std::vector<T> &from) {
    return from[std::uniform_int_distribution<size_t>(0, from.size() - 1)(random_)];
  }

  std::string anyName() {
    static const char *const kNames[] = {"a", "b", "c", "d", "e", "f"};
    return kNames[std::uniform_int_distribution<size_t>(0, 5)(random_)];
  }

  std::optional<uint64_t> childNamed(uint64_t parent, const std::string &name) const {
    for (const auto &[id, object] : objects_) {
      if (id && object.named && (object.parent == parent) && (object.name == name)) {
        return id;
      }
    }
    return std::nullopt;
  }

  Outcome done(bool ok) { return ok ? kDone : kFailed; }

  Outcome create(bool directory) {
    auto parent = any(pick(true, false));
    auto name = anyName();
    if (childNamed(parent, name)) {
      return kSkipped;
    }

    auto id = nextId_++;
    auto what = std::string(directory ? "mkdir " : "create ") + pathOf(parent) + "/" + name;
    steps_.push_back(what);
    if (directory) {
      breaking();
    }
    return done(call(what, Kind::kOther, 0, [&] {
      Entry entry;
      if (!succeeds(mounted_->format.create(mounted_->reader, objects_[parent].inode, name,
                                            directory, directory ? kDirectoryMode : kFileMode,
                                            now(), entry))) {
        return false;
      }
      objects_[id] =
          Object{.directory = directory, .inode = entry.inode, .parent = parent, .name = name};
      return true;
    }));
  }

  // Sets a file's length as the library does: writing it back first when shrinking, then
  // dropping grants past what stays allocated.
  bool setSize(uint64_t id, uint64_t size) {
    auto &file = objects_[id];
    auto before = file.cache.size();
    if ((size < before) && !writeBack(id)) {
      return false;
    }

    auto what = "truncate " + describe(id) + " to " + std::to_string(size);
    return call(what, Kind::kOther, 0, [&] {
      Entry entry;
      if (!succeeds(mounted_->format.truncate(mounted_->reader, placeOf(id), size, now(), entry))) {
        return false;
      }
      auto kept = (size >= before) ? (before + kPage - 1) / kPage
                                   : std::min<uint64_t>(before, size) / kPage;
      std::erase_if(file.granted, [&](uint64_t page) { return page >= kept; });
      std::erase_if(file.dirty, [&](uint64_t page) { return page * kPage >= size; });
      file.cache.resize(size);
      auto volume = *file.volume;
      volume.resize(size);
      file.volume = std::make_shared<const Bytes>(std::move(volume));
      return true;
    });
  }

  std::string describe(uint64_t id) const {
    return objects_.at(id).named ? pathOf(id)
                                 : "removed file " + std::to_string(objects_.at(id).inode);
  }

  // Stores bytes as a program's write does: lengthening the file first, and asking the format to
  // allocate the pages it has not granted.
  bool store(uint64_t id, uint64_t offset, const Bytes &bytes) {
    auto &file = objects_[id];
    if ((offset + bytes.size() > file.cache.size()) && !setSize(id, offset + bytes.size())) {
      return false;
    }

    std::vector<std::pair<uint64_t, uint64_t>> runs;
    for (auto page = offset / kPage; page * kPage < offset + bytes.size(); ++page) {
      if (file.granted.count(page)) {
        continue;
      }
      if (!runs.empty() && (runs.back().first + runs.back().second == page)) {
        ++runs.back().second;
      } else {
        runs.push_back({page, 1});
      }
    }

    for (const auto &[first, count] : runs) {
      auto what = "allocate " + describe(id) + " pages " + std::to_string(first) + "+" +
                  std::to_string(count);
      auto ok = call(what, Kind::kOther, 0, [&] {
        Entry entry;
        return run(mounted_->format.allocate(mounted_->reader, placeOf(id), first * kPage,
                                             count * kPage, now(), entry));
      });
      if (!ok) {
        return false;
      }
      for (auto page = first; page < first + count; ++page) {
        file.granted.insert(page);
      }
    }

    std::copy(bytes.begin(), bytes.end(), file.cache.begin() + static_cast<ptrdiff_t>(offset));
    for (auto page = offset / kPage; page * kPage < offset + bytes.size(); ++page) {
      file.dirty.insert(page);
    }
    return true;
  }

  // Writes a file's dirty pages back as the library's writeback does: each run placed, written and
  // reported written a page at a time.
  bool writeBack(uint64_t id) {
    auto &file = objects_[id];
    if (file.dirty.empty()) {
      return true;
    }

    return call("write back " + describe(id), Kind::kOther, 0, [&] {
      auto size = file.cache.size();
      auto volume = *file.volume;
      auto ok = true;
      for (auto at = file.dirty.begin(); ok && (at != file.dirty.end());) {
        auto first = *at;
        auto count = uint64_t{1};
        while ((++at != file.dirty.end()) && (*at == first + count)) {
          ++count;
        }

        Bytes plain(count * kPage, 0);
        auto from = first * kPage;
        if (from < size) {
          auto length = std::min<uint64_t>(plain.size(), size - from);
          memcpy(plain.data(), file.cache.data() + from, length);
          memcpy(volume.data() + from, file.cache.data() + from, length);
        }

        for (uint64_t moved = 0; ok && (moved < plain.size());) {
          auto where = run(mounted_->format.place(mounted_->reader, file.inode, from + moved,
                                                  plain.size() - moved));
          if (!where.length) {
            ok = from + moved >= size;
            break;
          }
          auto chunk = std::min(where.length, plain.size() - moved);
          auto blocks = static_cast<uint32_t>(chunk / kBlock);
          auto buffer = run(mounted_->reader.claim());
          if (!where.block || !blocks || !buffer || (chunk > buffer.size())) {
            ok = false;
            break;
          }
          memcpy(buffer.data(), plain.data() + moved, chunk);
          if (where.key && !run(mounted_->format.sending(mounted_->reader, file.inode, where.block,
                                                         buffer.data(), chunk, where.key))) {
            ok = false;
            break;
          }
          ok = run(mounted_->reader.writeFrom(where.block, blocks, buffer, 0));
          for (uint64_t told = 0; ok && (told < chunk); told += kPage) {
            ok = run(mounted_->format.wrote(mounted_->reader, file.inode, from + moved + told,
                                            plain.data() + moved + told,
                                            std::min<uint64_t>(kPage, chunk - told)));
          }
          moved += chunk;
        }
      }
      if (ok) {
        for (auto page : file.dirty) {
          file.granted.erase(page);
        }
        file.dirty.clear();
        file.volume = std::make_shared<const Bytes>(std::move(volume));
      }
      return ok;
    });
  }

  Outcome write() {
    auto files = pick(false, true);
    auto held = pick(false, false, true);
    files.insert(files.end(), held.begin(), held.end());
    if (files.empty()) {
      return kSkipped;
    }
    auto id = any(files);
    auto size = objects_[id].cache.size();
    auto offset = std::uniform_int_distribution<uint64_t>(0, size + 2 * kPage)(random_);
    auto length = std::uniform_int_distribution<uint64_t>(1, 5 * kPage)(random_);
    if (offset + length > 24 * kPage) {
      return kSkipped;
    }
    Bytes bytes(length);
    for (auto &byte : bytes) {
      byte = static_cast<uint8_t>(random_());
    }
    steps_.push_back("write " + describe(id) + " " + std::to_string(length) + " at " +
                     std::to_string(offset));
    return done(store(id, offset, bytes));
  }

  Outcome truncate() {
    auto files = pick(false, true);
    if (files.empty()) {
      return kSkipped;
    }
    auto id = any(files);
    auto size = objects_[id].cache.size();
    auto to = std::uniform_int_distribution<uint64_t>(0, size + size / 2 + 100)(random_);
    steps_.push_back("truncate " + pathOf(id) + " to " + std::to_string(to));
    return done(setSize(id, to));
  }

  // Punches a hole as the library does: the format frees the pages, then the grants and the cached
  // pages in the range are dropped, written back or not. Sometimes past the end, which is ignored.
  Outcome punch() {
    auto files = pick(false, true);
    auto held = pick(false, false, true);
    files.insert(files.end(), held.begin(), held.end());
    if (files.empty()) {
      return kSkipped;
    }
    auto id = any(files);
    auto &file = objects_[id];
    auto size = file.cache.size();
    auto pages = (size + kPage - 1) / kPage;
    if (!pages) {
      return kSkipped;
    }
    auto first = std::uniform_int_distribution<uint64_t>(0, pages - 1)(random_);
    auto count = std::uniform_int_distribution<uint64_t>(1, pages - first + 1)(random_);
    auto what =
        "punch " + describe(id) + " pages " + std::to_string(first) + "+" + std::to_string(count);
    steps_.push_back(what);
    return done(call(what, Kind::kOther, 0, [&] {
      Entry entry;
      if (!run(mounted_->format.punch(mounted_->reader, placeOf(id), first * kPage, count * kPage,
                                      now(), entry))) {
        return false;
      }
      auto last = first + count;
      std::erase_if(file.granted, [&](uint64_t page) { return page >= first && page < last; });
      std::erase_if(file.dirty, [&](uint64_t page) { return page >= first && page < last; });
      auto from = static_cast<ptrdiff_t>(first * kPage);
      auto to = static_cast<ptrdiff_t>(std::min<uint64_t>(last * kPage, size));
      std::fill(file.cache.begin() + from, file.cache.begin() + to, 0);
      auto volume = *file.volume;
      std::fill(volume.begin() + from, volume.begin() + to, 0);
      file.volume = std::make_shared<const Bytes>(std::move(volume));
      return true;
    }));
  }

  Outcome writeBackOne() {
    std::vector<uint64_t> dirty;
    for (const auto &[id, object] : objects_) {
      if (!object.dirty.empty()) {
        dirty.push_back(id);
      }
    }
    if (dirty.empty()) {
      return kSkipped;
    }
    auto id = any(dirty);
    steps_.push_back("write back " + describe(id));
    return done(writeBack(id));
  }

  // Lets go of a removed file, as the library does once nothing has it open.
  bool release(uint64_t id) {
    auto inode = objects_[id].inode;
    return call("release " + describe(id), Kind::kOther, 0, [&] {
      if (!run(mounted_->format.release(mounted_->reader, inode))) {
        return false;
      }
      objects_.erase(id);
      return true;
    });
  }

  // A removed file is released at once, or a few steps later, as one a program held open is.
  bool removedFile(uint64_t id) {
    auto &file = objects_[id];
    file.named = false;
    file.parent = 0;
    if (std::uniform_int_distribution<int>(0, 3)(random_)) {
      return release(id);
    }
    return true;
  }

  bool isWithin(uint64_t id, uint64_t ancestor) const {
    for (auto at = id; at; at = objects_.at(at).parent) {
      if (at == ancestor) {
        return true;
      }
    }
    return !ancestor;
  }

  Outcome rename() {
    auto all = pick(true, true);
    if (all.size() < 2) {
      return kSkipped;
    }
    auto id = any(all);
    if (!id) {
      return kSkipped;
    }
    auto into = any(pick(true, false));
    auto to = anyName();
    if (objects_[id].directory && isWithin(into, id)) {
      return kSkipped;
    }
    auto existing = childNamed(into, to);
    if (existing &&
        ((*existing == id) || objects_[*existing].directory || objects_[id].directory)) {
      return kSkipped;
    }

    auto what = "rename " + pathOf(id) + " to " + pathOf(into) + "/" + to;
    steps_.push_back(what);
    if (objects_[id].directory) {
      breaking();
    }
    Inode displaced = 0;
    auto ok = call(what, Kind::kOther, 0, [&] {
      Entry renamed;
      auto &object = objects_[id];
      if (!succeeds(mounted_->format.rename(mounted_->reader, objects_[object.parent].inode,
                                            object.name, objects_[into].inode, to,
                                            existing.has_value(), renamed, displaced))) {
        return false;
      }
      if (existing) {
        objects_[*existing].named = false;
        objects_[*existing].parent = 0;
        objects_[*existing].inode = displaced;
      }
      object.parent = into;
      object.name = to;
      return true;
    });
    if (ok && existing) {
      ok = removedFile(*existing);
    }
    return done(ok);
  }

  Outcome remove() {
    std::vector<uint64_t> removable;
    for (auto id : pick(true, true)) {
      if (!id) {
        continue;
      }
      auto empty = std::none_of(objects_.begin(), objects_.end(), [&](const auto &other) {
        return other.second.named && (other.second.parent == id) && other.first;
      });
      if (!objects_[id].directory || empty) {
        removable.push_back(id);
      }
    }
    if (removable.empty()) {
      return kSkipped;
    }

    auto id = any(removable);
    auto what = "remove " + pathOf(id);
    steps_.push_back(what);
    auto &object = objects_[id];
    auto directory = objects_[object.parent].inode;
    auto name = object.name;
    if (object.directory) {
      breaking();
      return done(call(what, Kind::kOther, 0, [&] {
        if (!succeeds(mounted_->format.remove(mounted_->reader, directory, name))) {
          return false;
        }
        objects_.erase(id);
        return true;
      }));
    }

    auto ok = call(what, Kind::kOther, 0, [&] {
      Inode orphan = 0;
      if (!succeeds(mounted_->format.orphan(mounted_->reader, directory, name, orphan))) {
        return false;
      }
      objects_[id].inode = orphan;
      objects_[id].named = false;
      objects_[id].parent = 0;
      return true;
    });
    return done(ok && removedFile(id));
  }

  Outcome releaseHeld() {
    auto held = pick(false, false, true);
    if (held.empty()) {
      return kSkipped;
    }
    auto id = any(held);
    steps_.push_back("release " + describe(id));
    return done(writeBack(id) && release(id));
  }

  Outcome syncFile() {
    auto files = pick(false, true);
    if (files.empty()) {
      return kSkipped;
    }
    auto id = any(files);
    auto what = "fsync " + pathOf(id);
    steps_.push_back(what);
    if (!writeBack(id)) {
      return kFailed;
    }
    return done(call(what, Kind::kSyncFile, id, [&] {
      return run(mounted_->format.sync(mounted_->reader, objects_[id].inode));
    }));
  }

  Outcome syncDirectory() {
    auto id = any(pick(true, false));
    auto what = "fsync directory " + (id ? pathOf(id) : std::string("/"));
    steps_.push_back(what);
    return done(call(what, Kind::kSyncDirectory, 0, [&] {
      return run(mounted_->format.sync(mounted_->reader, objects_[id].inode));
    }));
  }

  // The library's volume-wide flush: everything written back, a commit, and the device flushed.
  Outcome commit() {
    steps_.push_back("commit");
    for (const auto &[id, object] : objects_) {
      if (!object.dirty.empty() && !writeBack(id)) {
        return kFailed;
      }
    }
    return done(call("commit", Kind::kCommit, 0, [&] {
      return run(mounted_->format.commit(mounted_->reader)) && run(mounted_->reader.flush());
    }));
  }

  // Tells the device which free blocks it need not keep, as the library does after a commit.
  Outcome discard() {
    steps_.push_back("discard free blocks");
    return done(call("discard free blocks", Kind::kOther, 0,
                     [&] { return run(mounted_->format.discardFree(mounted_->reader)); }));
  }

  // Goes over every block the volume names, as one asked for does, which commits what it records.
  Outcome scrub() {
    steps_.push_back("scrub");
    return done(call("scrub", Kind::kOther, 0, [&] {
      ScrubReport report;
      return run(mounted_->format.scrub(mounted_->reader, true, true, report)) && !report.damaged;
    }));
  }

  // Stops the volume with nothing committed and mounts it again, so what follows goes on from what
  // the intent log gave back, on the same checkpoint and in the same log.
  Outcome restart() {
    if (!restarts_) {
      return kSkipped;
    }
    steps_.push_back("stop and mount again");
    auto first = device_.events().size();

    // Everything written reached the device: a stop that loses some of it is one of those checked.
    if (!run(mounted_->reader.flush())) {
      failure_ = "flushing the device failed";
      return kFailed;
    }
    mounted_ = std::make_unique<Mounted>(device_);
    Walked walked;
    std::string why;
    if (!mounted_->mount()) {
      failure_ = "the volume did not mount again";
      return kFailed;
    }
    if (!mounted_->walk(mounted_->format.root(), "", walked, why)) {
      failure_ = "mounted again: " + why;
      return kFailed;
    }

    const auto &last = calls_.back().durable;
    auto held =
        std::ranges::find_if(last, [&](const State &state) { return matches(walked, state); });
    if (held == last.end()) {
      failure_ = "mounted again, the volume holds what no fsync or commit left it:\n" +
                 describeDifference(walked, last);
      return kFailed;
    }

    // Whatever was not durable is gone, and so is every file only a program had.
    auto state = *held;
    objects_.clear();
    objects_[0] = Object{.directory = true, .inode = mounted_->format.root()};
    for (const auto &[path, named] : state.names) {
      auto slash = path.rfind('/');
      Object object{.directory = named.second,
                    .inode = walked.names.at(path).first,
                    .parent = slash ? state.names.at(path.substr(0, slash)).first : 0,
                    .name = path.substr(slash + 1)};
      if (!named.second) {
        object.volume = state.contents.at(named.first);
        object.cache = *object.volume;
      }
      objects_[named.first] = std::move(object);
    }
    broken_ = false;
    calls_.push_back(
        Call{"stop and mount again", first, device_.events().size(), {std::move(state)}, {}});
    return kDone;
  }

  std::unique_ptr<Mounted> &mounted_;
  MemoryDevice &device_;
  std::mt19937_64 random_;
  bool restarts_;
  std::map<uint64_t, Object> objects_;
  uint64_t nextId_ = 1;
  uint64_t clock_ = 1700000000;
  std::vector<Call> calls_;
  std::vector<std::string> steps_;
  std::string failure_;

  // Whether a change to names that no record says was made since the last commit, and the format's
  // names just before it.
  bool broken_ = false;
  State atBreak_;
};

// A volume stopped part way through a workload: the first `prefix` requests of its record reached
// the device, except that of the writes after the last flush among them only `kept` did, if given,
// with a block written only part way if `torn` names one.
struct Stop {
  size_t prefix = 0;
  std::optional<std::vector<bool>> kept;

  // Which block of the writes after the last flush landed only as its first `sectors` 512-byte
  // sectors, counted over those writes' blocks in order.
  std::optional<std::pair<size_t, uint32_t>> torn;

  std::string describe() const {
    auto text = "after " + std::to_string(prefix) + " request(s)";
    if (kept) {
      auto count = std::count(kept->begin(), kept->end(), true);
      text += ", " + std::to_string(count) + " of the " + std::to_string(kept->size()) +
              " block(s) written since the last flush kept";
    }
    if (torn) {
      text += ", block " + std::to_string(torn->first) + " of them torn after " +
              std::to_string(torn->second) + " sector(s)";
    }
    return text;
  }
};

// Every block a write since the last flush of `prefix` wrote, in order: the units a stop keeps or
// drops independently.
std::vector<std::pair<size_t, uint64_t>> unflushed(const std::vector<MemoryDevice::Event> &events,
                                                   size_t prefix) {
  size_t since = 0;
  for (size_t at = 0; at < prefix; ++at) {
    if (events[at].kind == MemoryDevice::Kind::kFlush) {
      since = at + 1;
    }
  }
  std::vector<std::pair<size_t, uint64_t>> blocks;
  for (auto at = since; at < prefix; ++at) {
    if (events[at].kind == MemoryDevice::Kind::kWrite) {
      for (uint64_t block = 0; block < events[at].count; ++block) {
        blocks.push_back({at, block});
      }
    }
  }
  return blocks;
}

// The device's contents at a stop.
Bytes stopped(const Bytes &start, const std::vector<MemoryDevice::Event> &events,
              const Stop &stop) {
  Bytes image = start;
  auto later = unflushed(events, stop.prefix);
  std::set<std::pair<size_t, uint64_t>> dropped;
  std::optional<std::pair<size_t, uint64_t>> torn;
  for (size_t index = 0; index < later.size(); ++index) {
    if (stop.kept && !(*stop.kept)[index]) {
      dropped.insert(later[index]);
    }
    if (stop.torn && (stop.torn->first == index)) {
      torn = later[index];
    }
  }

  for (size_t at = 0; at < stop.prefix; ++at) {
    const auto &event = events[at];
    if (event.kind == MemoryDevice::Kind::kDiscard) {
      // What a device may make discarded blocks read as, which nothing should read.
      memset(image.data() + event.block * kBlock, 0xa5, event.count * kBlock);
      continue;
    }
    if (event.kind != MemoryDevice::Kind::kWrite) {
      continue;
    }
    for (uint64_t block = 0; block < event.count; ++block) {
      if (dropped.count({at, block})) {
        continue;
      }
      auto length = size_t{kBlock};
      if (torn && (*torn == std::pair{at, block})) {
        length = size_t{stop.torn->second} * 512;
      }
      memcpy(image.data() + (event.block + block) * kBlock, event.bytes.data() + block * kBlock,
             length);
    }
  }
  return image;
}

// The calls of a workload that a stop has certainly seen return, and those it may have stopped
// part way through, as the states the volume may hold.
std::vector<State> acceptable(const std::vector<Call> &calls,
                              const std::vector<MemoryDevice::Event> &events, size_t prefix) {
  size_t flushed = 0;
  for (size_t at = 0; at < prefix; ++at) {
    if (events[at].kind == MemoryDevice::Kind::kFlush) {
      flushed = at + 1;
    }
  }

  // The last call certainly finished: one whose requests all came before the last flush the stop
  // kept, or one that made none and was followed by a request the stop kept. Calls after it that
  // made a request the stop kept, or made none just before the stop, may have.
  size_t last = 0;
  std::vector<size_t> maybe;
  for (size_t index = 0; index < calls.size(); ++index) {
    const auto &call = calls[index];
    auto silent = call.first == call.end;
    auto complete = silent ? (call.first < prefix) : (call.end <= flushed);
    if (complete || !index) {
      last = index;
      maybe.clear();
    } else if (silent ? (call.first == prefix) : (call.first < prefix)) {
      maybe.push_back(index);
    }
  }

  auto states = calls[last].durable;
  for (auto index : maybe) {
    for (const auto &state : calls[index].durable) {
      addState(states, state);
    }
    for (const auto &state : calls[index].during) {
      addState(states, state);
    }
  }
  return states;
}

// Mounts a stopped volume and holds it to what its workload promised. Empty if it passes, or what
// failed.
// Checks a stopped volume four ways: it mounts and reads whole, and `judge` says what is wrong with
// what it read, if anything; it mounts again with nothing committed and reads the same; it commits,
// mounts and reads the same; and a repair finds nothing to do.
std::string checkWith(Bytes image, const std::function<std::string(const Walked &)> &judge) {
  MemoryDevice device(kBlock, std::move(image));

  Walked first;
  {
    Mounted mounted(device);
    std::string why;
    if (!mounted.mount()) {
      return "the volume did not mount";
    }
    if (!mounted.walk(mounted.format.root(), "", first, why)) {
      return why;
    }
    if (auto wrong = judge(first); !wrong.empty()) {
      return wrong;
    }
  }

  // Stopped again straight after that mount, which may have written what its replay changed.
  {
    Mounted mounted(device);
    Walked again;
    std::string why;
    if (!mounted.mount()) {
      return "the volume did not mount a second time";
    }
    if (!mounted.walk(mounted.format.root(), "", again, why)) {
      return "a second mount: " + why;
    }
    if (!(again == first)) {
      return "a second mount read something else";
    }
    if (!finish(mounted.executor, mounted.format.commit(mounted.reader))) {
      return "committing after mounting failed";
    }
  }

  {
    Mounted mounted(device);
    Walked committed;
    std::string why;
    if (!mounted.mount()) {
      return "the volume did not mount after a commit";
    }
    if (!mounted.walk(mounted.format.root(), "", committed, why)) {
      return "after a commit: " + why;
    }
    if (!(committed == first)) {
      return "a mount after a commit read something else";
    }
  }

  {
    MemoryDevice copy(kBlock, device.contents());
    Mounted mounted(copy);
    ScrubReport report;
    if (!finish(mounted.executor, mounted.reader.describe()) ||
        !finish(mounted.executor, mounted.format.repair(mounted.reader, false, report))) {
      return "repairing the volume failed";
    }
    if (report.fellBack || report.freed || report.claimed || report.numbers || report.reattached ||
        report.holes || report.damaged) {
      char text[256];
      snprintf(text, sizeof(text),
               "repair found work: fell back %d, freed %llu, claimed %llu, numbers %llu, "
               "reattached %llu, holes %llu, damaged %llu",
               report.fellBack, static_cast<unsigned long long>(report.freed),
               static_cast<unsigned long long>(report.claimed),
               static_cast<unsigned long long>(report.numbers),
               static_cast<unsigned long long>(report.reattached),
               static_cast<unsigned long long>(report.holes),
               static_cast<unsigned long long>(report.damaged));
      return text;
    }
  }
  return {};
}

std::string check(Bytes image, const std::vector<State> &states) {
  return checkWith(std::move(image), [&](const Walked &walked) {
    if (std::none_of(states.begin(), states.end(),
                     [&](const State &state) { return matches(walked, state); })) {
      return "the volume holds what no fsync or commit left it:\n" +
             describeDifference(walked, states);
    }
    return std::string();
  });
}

Bytes emptyVolume(uint8_t first = 1) {
  uint8_t uuid[desktopfs::kUuidSize] = {first, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  desktopfs::EmptyVolume layout;
  if (!layout.layout(kVolumeBlocks, "Crash", uuid, 1700000000)) {
    fprintf(stderr, "desktopfs-crashpoints: %llu blocks cannot hold a volume.\n",
            static_cast<unsigned long long>(kVolumeBlocks));
    exit(1);
  }
  Bytes image(kVolumeBlocks * kBlock, 0);
  for (const auto &[first, end] : layout.runs()) {
    for (auto at = first; at < end; ++at) {
      layout.fill(at, image.data() + at * kBlock);
    }
  }
  return image;
}

void keepImage(const Options &options, const std::string &name, const Bytes &image) {
  if (options.keep.empty()) {
    return;
  }
  auto path = options.keep + "/" + name + ".img";
  if (auto *file = fopen(path.c_str(), "wb")) {
    fwrite(image.data(), 1, image.size(), file);
    fclose(file);
    fprintf(stderr, "  The volume is %s.\n", path.c_str());
  }
}

void keepImage(const Options &options, uint64_t seed, size_t index, const Bytes &image) {
  keepImage(options, "crash-" + std::to_string(seed) + "-" + std::to_string(index), image);
}

// Every stop of a record of requests: after each, and where a flush comes next or the record ends,
// every subset of the writes since the last one that may have reached the device: each with one
// dropped, a few at random, and one with a block torn.
std::vector<Stop> stopsOf(const std::vector<MemoryDevice::Event> &events, const Options &options,
                          uint64_t seed) {
  std::vector<Stop> stops;
  std::mt19937_64 random(seed ^ 0x5eedc0de);
  for (size_t prefix = 0; prefix <= events.size(); ++prefix) {
    stops.push_back(Stop{.prefix = prefix});

    auto ends = (prefix == events.size()) || (events[prefix].kind == MemoryDevice::Kind::kFlush);
    auto blocks = unflushed(events, prefix);
    if (!ends || (blocks.size() < 2)) {
      continue;
    }
    for (size_t drop = 0; drop < blocks.size(); ++drop) {
      std::vector<bool> kept(blocks.size(), true);
      kept[drop] = false;
      stops.push_back(Stop{.prefix = prefix, .kept = kept});
    }
    for (uint64_t subset = 0; subset < options.subsets; ++subset) {
      std::vector<bool> kept(blocks.size());
      for (size_t index = 0; index < kept.size(); ++index) {
        kept[index] = random() & 1;
      }
      stops.push_back(Stop{.prefix = prefix, .kept = kept});
    }
    auto torn = std::uniform_int_distribution<size_t>(0, blocks.size() - 1)(random);
    auto sectors = std::uniform_int_distribution<uint32_t>(1, kBlock / 512 - 1)(random);
    stops.push_back(Stop{.prefix = prefix, .torn = std::pair{torn, sectors}});
  }
  return stops;
}

// Runs one workload and checks every stop of it. False if any failed.
bool runWorkload(const Options &options, uint64_t seed) {
  auto start = emptyVolume();
  MemoryDevice device(kBlock, start);

  TheLog.lines.clear();
  auto mounted = std::make_unique<Mounted>(device);
  if (!mounted->mount()) {
    fprintf(stderr, "Workload %llu: the empty volume did not mount.\n",
            static_cast<unsigned long long>(seed));
    return false;
  }
  start = device.contents();
  device.record(true);

  Workload workload(mounted, device, seed);
  for (uint64_t step = 0; step < options.operations; ++step) {
    bool ok = false;
    try {
      ok = workload.step();
    } catch (const Stuck &) {
    }
    if (!ok) {
      fprintf(stderr, "Workload %llu failed at step %llu: %s\n",
              static_cast<unsigned long long>(seed), static_cast<unsigned long long>(step),
              workload.failure().c_str());
      for (const auto &line : TheLog.lines) {
        fprintf(stderr, "  %s\n", line.c_str());
      }
      return false;
    }
  }

  const auto &events = device.events();
  auto stops = stopsOf(events, options, seed);

  if (options.verbose) {
    fprintf(stderr, "Workload %llu: %zu step(s), %zu call(s), %zu request(s), %zu stop(s)\n",
            static_cast<unsigned long long>(seed), workload.steps().size(), workload.calls().size(),
            events.size(), stops.size());
    for (const auto &call : workload.calls()) {
      fprintf(stderr, "  [%zu, %zu) %s, %zu durable state(s)\n", call.first, call.end,
              call.what.c_str(), call.durable.size());
      for (auto at = call.first; at < call.end; ++at) {
        const auto &event = events[at];
        static const char *const kKinds[] = {"write", "flush", "discard"};
        fprintf(stderr, "    %zu: %s %llu+%llu\n", at, kKinds[static_cast<int>(event.kind)],
                static_cast<unsigned long long>(event.block),
                static_cast<unsigned long long>(event.count));
      }
    }
  }

  size_t failed = 0;
  for (size_t index = 0; index < stops.size(); ++index) {
    if ((options.only >= 0) && (index != static_cast<size_t>(options.only))) {
      continue;
    }
    const auto &stop = stops[index];
    auto image = stopped(start, events, stop);
    auto states = acceptable(workload.calls(), events, stop.prefix);

    TheLog.lines.clear();
    TheLog.echo = options.only >= 0;
    std::string why;
    try {
      why = check(image, states);
    } catch (const Stuck &) {
      why = "an operation suspended and never finished";
    } catch (const std::exception &error) {
      why = std::string("an exception: ") + error.what();
    }
    if (why.empty()) {
      continue;
    }

    ++failed;
    fprintf(stderr, "Workload %llu, stop %zu (%s): %s\n", static_cast<unsigned long long>(seed),
            index, stop.describe().c_str(), why.c_str());
    if (failed == 1) {
      fprintf(stderr, "  The workload:\n");
      for (const auto &step : workload.steps()) {
        fprintf(stderr, "    %s\n", step.c_str());
      }
      fprintf(stderr, "  Its calls, by the requests each made:\n");
      for (const auto &call : workload.calls()) {
        fprintf(stderr, "    [%zu, %zu) %s\n", call.first, call.end, call.what.c_str());
      }
      fprintf(stderr, "  The format's log while checking it:\n");
      for (const auto &line : TheLog.lines) {
        fprintf(stderr, "    %s\n", line.c_str());
      }
      keepImage(options, seed, index, image);
    }
    if (failed >= 5) {
      fprintf(stderr, "  ...stopping at five.\n");
      break;
    }
  }

  printf("Workload %llu: %zu step(s), %zu request(s), %zu stop(s) checked, %zu failed.\n",
         static_cast<unsigned long long>(seed), workload.steps().size(), events.size(),
         options.only >= 0 ? size_t{1} : stops.size(), failed);
  return !failed;
}

// A volume whose partition was extended under it: a workload's volume, committed, on a device
// larger by a random amount, which its first mount grows to fill. Every stop of that mount must
// read what the workload left, as check() reads it, and the mount that finishes must leave the
// volume the device's size. With --keep, the grown volume is kept too, for mkdesktopfs.py --check.
bool runGrowing(const Options &options, uint64_t seed) {
  Walked expected;
  Bytes image;
  {
    MemoryDevice device(kBlock, emptyVolume());
    TheLog.lines.clear();
    auto mounted = std::make_unique<Mounted>(device);
    if (!mounted->mount()) {
      fprintf(stderr, "Growing %llu: the empty volume did not mount.\n",
              static_cast<unsigned long long>(seed));
      return false;
    }
    device.record(true);
    Workload workload(mounted, device, seed);
    std::string why;
    for (uint64_t step = 0; step < options.operations; ++step) {
      auto ok = false;
      try {
        ok = workload.step();
      } catch (const Stuck &) {
      }
      if (!ok) {
        fprintf(stderr, "Growing %llu failed at step %llu: %s\n",
                static_cast<unsigned long long>(seed), static_cast<unsigned long long>(step),
                workload.failure().c_str());
        return false;
      }
    }
    if (!finish(mounted->executor, mounted->format.commit(mounted->reader)) ||
        !mounted->walk(mounted->format.root(), "", expected, why)) {
      fprintf(stderr, "Growing %llu: the workload's volume did not commit and read: %s\n",
              static_cast<unsigned long long>(seed), why.c_str());
      return false;
    }
    image = device.contents();
  }

  // At least a root area more, which is the least it grows by, and up to four times as large; or,
  // one time in four, past the first block of free map, which then takes two or three.
  constexpr uint64_t kMapSpan = desktopfs::kBlockSize * 8;
  std::mt19937_64 random(seed ^ 0x9e0f);
  auto wide = !(seed % 4);
  auto blocks = std::uniform_int_distribution<uint64_t>(
      wide ? kMapSpan + 1 : kVolumeBlocks + desktopfs::kRootAreaBlocks,
      wide ? 3 * kMapSpan : 4 * kVolumeBlocks)(random);
  image.resize(blocks * kBlock, 0);

  MemoryDevice device(kBlock, Bytes(image));
  device.record(true);
  TheLog.lines.clear();
  {
    Mounted mounted(device);
    Space space;
    Walked grown;
    std::string why;
    if (!mounted.mount() ||
        !finish(mounted.executor, mounted.format.space(mounted.reader, space)) ||
        (space.totalBlocks != blocks) || !mounted.walk(mounted.format.root(), "", grown, why) ||
        !(grown == expected)) {
      fprintf(stderr, "Growing %llu: the volume did not grow to %llu blocks and read the same.\n",
              static_cast<unsigned long long>(seed), static_cast<unsigned long long>(blocks));
      for (const auto &line : TheLog.lines) {
        fprintf(stderr, "  %s\n", line.c_str());
      }
      return false;
    }
  }
  keepImage(options, "grown-" + std::to_string(seed), device.contents());

  const auto &events = device.events();
  auto stops = stopsOf(events, options, seed);
  size_t failed = 0;
  for (size_t index = 0; index < stops.size(); ++index) {
    if ((options.only >= 0) && (index != static_cast<size_t>(options.only))) {
      continue;
    }
    auto stoppedAt = stopped(image, events, stops[index]);
    TheLog.lines.clear();
    TheLog.echo = options.only >= 0;
    std::string why;
    try {
      why = checkWith(stoppedAt, [&](const Walked &walked) {
        return (walked == expected) ? std::string() : std::string("the volume reads otherwise");
      });
    } catch (const Stuck &) {
      why = "an operation suspended and never finished";
    }
    if (why.empty()) {
      continue;
    }
    ++failed;
    fprintf(stderr, "Growing %llu, stop %zu (%s): %s\n", static_cast<unsigned long long>(seed),
            index, stops[index].describe().c_str(), why.c_str());
    if (failed == 1) {
      for (const auto &line : TheLog.lines) {
        fprintf(stderr, "    %s\n", line.c_str());
      }
      keepImage(options, seed, index, stoppedAt);
    }
    if (failed >= 5) {
      fprintf(stderr, "  ...stopping at five.\n");
      break;
    }
  }

  printf("Growing %llu: %llu to %llu blocks, %zu request(s), %zu stop(s) checked, %zu failed.\n",
         static_cast<unsigned long long>(seed), static_cast<unsigned long long>(kVolumeBlocks),
         static_cast<unsigned long long>(blocks), events.size(),
         options.only >= 0 ? size_t{1} : stops.size(), failed);
  return !failed;
}

// A stream as the sending volume makes it, read by the receiving one as it would read a channel.
// Each volume has an executor of its own, which the sender's pieces are finished on.
class Pulled : public Incoming {
public:
  Pulled(base::Executor &executor, Sending &sending, size_t cut = ~size_t{0})
      : executor_(executor), sending_(sending), cut_(cut) {}

  base::Async<bool> read(size_t wanted, std::vector<uint8_t> &into) override {
    while ((held_.size() == at_) && !ended_) {
      held_.clear();
      at_ = 0;
      if (!finish(executor_, sending_.next(held_))) {
        co_return false;
      }
      ended_ = held_.empty();
    }
    auto count = std::min({wanted, held_.size() - at_, cut_ - given_});
    into.insert(into.end(), held_.begin() + static_cast<ptrdiff_t>(at_),
                held_.begin() + static_cast<ptrdiff_t>(at_ + count));
    at_ += count;
    given_ += count;
    co_return true;
  }

  size_t given() const { return given_; }

private:
  base::Executor &executor_;
  Sending &sending_;
  std::vector<uint8_t> held_;
  size_t at_ = 0;
  bool ended_ = false;

  // Where the stream is cut short, as a sender stopping part way leaves it.
  size_t cut_;
  size_t given_ = 0;
};

// Writes bytes into a file as the library does, outside any workload's model: lengthened first,
// each page allocated, then placed, written and reported written.
bool writeDirect(Mounted &mounted, const Place &file, uint64_t offset, const Bytes &bytes,
                 uint64_t when) {
  Entry entry;
  auto &format = mounted.format;
  auto &reader = mounted.reader;
  auto &executor = mounted.executor;
  if (!finish(executor, format.allocate(reader, file, offset, bytes.size(), when, entry))) {
    return false;
  }
  auto first = offset / kPage * kPage;
  Bytes plain((offset + bytes.size() - first + kPage - 1) / kPage * kPage, 0);
  std::copy(bytes.begin(), bytes.end(), plain.begin() + static_cast<ptrdiff_t>(offset - first));
  for (uint64_t moved = 0; moved < plain.size();) {
    auto where =
        finish(executor, format.place(reader, file.inode, first + moved, plain.size() - moved));
    auto chunk = std::min(where.length, plain.size() - moved);
    auto buffer = finish(executor, reader.claim());
    if (!where.block || !chunk || !buffer || (chunk > buffer.size())) {
      return false;
    }
    memcpy(buffer.data(), plain.data() + moved, chunk);
    if (!finish(executor,
                reader.writeFrom(where.block, static_cast<uint32_t>(chunk / kBlock), buffer, 0))) {
      return false;
    }
    for (uint64_t told = 0; told < chunk; told += kPage) {
      if (!finish(executor, format.wrote(reader, file.inode, first + moved + told,
                                         plain.data() + moved + told, kPage))) {
        return false;
      }
    }
    moved += chunk;
  }
  return true;
}

// What differs between two volumes read whole, for a failure to say.
std::string compareWalks(const Walked &sent, const Walked &received) {
  for (const auto &[path, named] : sent.names) {
    auto found = received.names.find(path);
    if (found == received.names.end()) {
      return path + " was not received";
    }
    if (found->second != named) {
      return path + " was received as another object";
    }
    if (received.attributes.at(path) != sent.attributes.at(path)) {
      return path + " was received with another mode, time or length";
    }
    if (!named.second && (received.contents.at(path) != sent.contents.at(path))) {
      return path + " was received holding something else";
    }
  }
  for (const auto &[path, named] : received.names) {
    if (!sent.names.contains(path)) {
      return path + " was received, and the snapshot sent does not have it";
    }
  }
  return {};
}

// Reads a volume whole, and checks a repair of a copy finds nothing to do: so that receiving left
// what its maps and lists say. Empty if all is well.
std::string readReceived(MemoryDevice &device, Walked &into) {
  {
    Mounted mounted(device);
    std::string why;
    if (!mounted.mount()) {
      return "the replica did not mount";
    }
    Replica replica;
    if (!mounted.format.replica(replica) || replica.receiving) {
      return "the replica does not say it is one, or says it is receiving";
    }
    if (!mounted.walk(mounted.format.root(), "", into, why)) {
      return why;
    }
  }
  MemoryDevice copy(kBlock, device.contents());
  Mounted mounted(copy);
  ScrubReport report;
  if (!finish(mounted.executor, mounted.reader.describe()) ||
      !finish(mounted.executor, mounted.format.repair(mounted.reader, false, report))) {
    return "repairing the replica failed";
  }
  if (report.fellBack || report.freed || report.claimed || report.numbers || report.reattached ||
      report.holes || report.damaged) {
    char text[256];
    snprintf(text, sizeof(text),
             "repairing the replica found work: freed %llu, claimed %llu, numbers %llu, "
             "reattached %llu, damaged %llu",
             static_cast<unsigned long long>(report.freed),
             static_cast<unsigned long long>(report.claimed),
             static_cast<unsigned long long>(report.numbers),
             static_cast<unsigned long long>(report.reattached),
             static_cast<unsigned long long>(report.damaged));
    return text;
  }
  return {};
}

// Sends `name` of the volume `source` holds, since `from` if not empty, to the volume on `device`,
// stopping after `cut` bytes of the stream. The receiver's answer.
SystemCallError sendTo(Mounted &source, const std::string &name, const std::string &from,
                       MemoryDevice &device, size_t cut = ~size_t{0}) {
  std::unique_ptr<Sending> sending;
  auto sent = finish(source.executor, source.format.send(source.reader, name, from, sending));
  if (sent != SystemCallError::kSuccess) {
    return sent;
  }
  Mounted receiving(device);
  if (!receiving.mount()) {
    return SystemCallError::kBadFormat;
  }
  Pulled stream(source.executor, *sending, cut);
  std::string snapshot;
  auto status = finish(receiving.executor,
                       receiving.format.receive(receiving.reader, stream, [] {}, snapshot));
  if ((status == SystemCallError::kSuccess) && (snapshot != name)) {
    return SystemCallError::kUnexpected;
  }
  return status;
}

// Changes the source outside its workload's model: a file deep enough for a tree of three levels,
// changed in its middle, a clone of a file and two files' contents exchanged, in a directory of
// names the workload never makes.
bool changeOutside(Mounted &source, std::mt19937_64 &random, uint64_t when, bool first) {
  auto &format = source.format;
  auto &reader = source.reader;
  auto &executor = source.executor;
  auto root = format.root();
  Entry extra;
  std::vector<Entry> listed;
  if (!succeeds(executor, format.list(reader, root, listed))) {
    return false;
  }
  auto found = std::find_if(listed.begin(), listed.end(),
                            [](const Entry &entry) { return entry.name == "Extra"; });
  if (found != listed.end()) {
    extra = *found;
  } else if (!succeeds(executor, format.create(reader, root, "Extra", true, 0755, when, extra))) {
    return false;
  }

  auto file = [&](const std::string &name, Entry &into) {
    std::vector<Entry> inside;
    if (!succeeds(executor, format.list(reader, extra.inode, inside))) {
      return false;
    }
    for (const auto &entry : inside) {
      if (entry.name == name) {
        into = entry;
        return true;
      }
    }
    return succeeds(executor, format.create(reader, extra.inode, name, false, 0644, when, into));
  };
  auto bytes = [&](size_t length) {
    Bytes made(length);
    for (auto &byte : made) {
      byte = static_cast<uint8_t>(random());
    }
    return made;
  };

  Entry big;
  Entry one;
  Entry other;
  Entry copy;
  if (!file("Big", big) || !file("One", one) || !file("Other", other) || !file("Copy", copy)) {
    return false;
  }
  auto place = [&](const Entry &entry) { return Place{extra.inode, entry.name, entry.inode}; };

  if (first) {
    // Blocks under the first two levels of nodes and one under a third, with holes between.
    for (auto block : {uint64_t{0}, uint64_t{1}, uint64_t{130}, uint64_t{16500}}) {
      if (!writeDirect(source, place(big), block * kBlock, bytes(kBlock + 7), when)) {
        return false;
      }
    }
    return writeDirect(source, place(one), 0, bytes(3 * kBlock), when) &&
           writeDirect(source, place(other), 0, bytes(kBlock / 2), when);
  }

  // Changed in its middle and shortened to fewer levels, which frees nodes and blocks past its
  // end, and then lengthened with a hole; a clone, and an exchange.
  Entry entry;
  if (!writeDirect(source, place(big), 130 * kBlock + 100, bytes(300), when) ||
      !succeeds(executor, format.truncate(reader, place(big), 140 * kBlock + 5, when, entry)) ||
      !succeeds(executor, format.truncate(reader, place(big), 200 * kBlock, when, entry)) ||
      !finish(executor, format.commit(reader)) ||
      !finish(executor, format.clone(reader, place(one), place(copy), when, entry))) {
    return false;
  }
  Entry swapped;
  return finish(executor, format.exchange(reader, place(one), place(other), entry, swapped));
}

// Sends a snapshot of a volume a random workload made to an empty volume, then what changed by a
// second snapshot, and checks what the replica holds each time against the snapshot sent; the
// second stream again from every place a stop during it could leave the replica, and cut short.
bool runSending(const Options &options, uint64_t seed) {
  auto fail = [&](const std::string &why) {
    fprintf(stderr, "Sending %llu: %s\n", static_cast<unsigned long long>(seed), why.c_str());
    for (const auto &line : TheLog.lines) {
      fprintf(stderr, "  %s\n", line.c_str());
    }
    return false;
  };

  TheLog.lines.clear();
  MemoryDevice sourceDevice(kBlock, emptyVolume(1));
  auto source = std::make_unique<Mounted>(sourceDevice);
  if (!source->mount()) {
    return fail("the empty volume did not mount");
  }
  std::mt19937_64 random(seed ^ 0x5e4d);
  uint64_t clock = 1800000000;

  // Each phase: half the operations, changes outside the model, a snapshot, and the volume read
  // whole as the snapshot keeps it. The workload stops nothing, since its model has none of those
  // changes.
  Workload workload(source, sourceDevice, seed, false);
  auto phase = [&](const std::string &name, bool first, Walked &into) {
    for (uint64_t step = 0; step < (options.operations + 1) / 2; ++step) {
      auto ok = false;
      try {
        ok = workload.step();
      } catch (const Stuck &) {
      }
      if (!ok) {
        return fail("the workload failed: " + workload.failure());
      }
    }
    std::string why;
    if (!changeOutside(*source, random, ++clock, first)) {
      return fail("changing the source failed");
    }
    if (finish(source->executor, source->format.snapshot(source->reader, name, ++clock)) !=
        SystemCallError::kSuccess) {
      return fail("taking \"" + name + "\" failed");
    }
    if (!source->walk(source->format.root(), "", into, why)) {
      return fail("reading the source: " + why);
    }
    return true;
  };

  Walked one;
  if (!phase("one", true, one)) {
    return false;
  }
  MemoryDevice replica(kBlock, emptyVolume(2));
  auto status = sendTo(*source, "one", "", replica);
  if (status != SystemCallError::kSuccess) {
    return fail("receiving \"one\" failed with " + std::to_string(static_cast<long>(status)));
  }
  Walked received;
  auto why = readReceived(replica, received);
  if (why.empty()) {
    why = compareWalks(one, received);
  }
  if (!why.empty()) {
    return fail("after \"one\": " + why);
  }

  // Refused, with nothing changed: a full stream to a volume holding something, and a stream
  // from a snapshot the volume does not have.
  MemoryDevice empty(kBlock, emptyVolume(3));
  if ((sendTo(*source, "one", "", replica) != SystemCallError::kExists) ||
      (sendTo(*source, "one", "", empty) != SystemCallError::kSuccess) ||
      (sendTo(*source, "one", "", empty) != SystemCallError::kExists)) {
    return fail("a stream the replica should refuse was not refused");
  }

  Walked two;
  if (!phase("two", false, two)) {
    return false;
  }
  MemoryDevice fresh(kBlock, emptyVolume(4));
  if (sendTo(*source, "two", "one", fresh) != SystemCallError::kNotFound) {
    return fail("a stream from a snapshot an empty volume lacks was not refused");
  }

  auto before = replica.contents();
  replica.record(true);
  status = sendTo(*source, "two", "one", replica);
  if (status != SystemCallError::kSuccess) {
    return fail("receiving \"two\" failed with " + std::to_string(static_cast<long>(status)));
  }
  received = {};
  why = readReceived(replica, received);
  if (why.empty()) {
    why = compareWalks(two, received);
  }
  if (!why.empty()) {
    return fail("after \"two\": " + why);
  }

  // Stopped part way, at every request the receive made: the replica mounts, and receiving the
  // same stream again ends as receiving it whole did, or finds it whole already.
  auto events = replica.events();
  size_t stops = 0;
  for (size_t prefix = 0; prefix <= events.size(); ++prefix) {
    auto ends = (prefix == events.size()) || (events[prefix].kind == MemoryDevice::Kind::kFlush);
    if (!ends && (prefix % 7)) {
      continue;
    }
    ++stops;
    TheLog.lines.clear();
    MemoryDevice halted(kBlock, stopped(before, events, Stop{.prefix = prefix}));
    auto again = sendTo(*source, "two", "one", halted);
    if ((again != SystemCallError::kSuccess) && (again != SystemCallError::kExists)) {
      return fail("receiving \"two\" again after a stop at request " + std::to_string(prefix) +
                  " failed with " + std::to_string(static_cast<long>(again)));
    }
    Walked after;
    why = readReceived(halted, after);
    if (why.empty()) {
      why = compareWalks(two, after);
    }
    if (!why.empty()) {
      return fail("after a stop at request " + std::to_string(prefix) + ": " + why);
    }
  }

  // Cut short, which is refused once it is found out, and then received whole.
  std::unique_ptr<Sending> sending;
  size_t length = 0;
  if (finish(source->executor, source->format.send(source->reader, "two", "one", sending)) !=
      SystemCallError::kSuccess) {
    return fail("sending \"two\" failed");
  }
  for (std::vector<uint8_t> piece;; piece.clear()) {
    if (!finish(source->executor, sending->next(piece))) {
      return fail("sending \"two\" failed part way");
    }
    if (piece.empty()) {
      break;
    }
    length += piece.size();
  }
  sending.reset();
  MemoryDevice cut(kBlock, before);
  auto at = std::uniform_int_distribution<size_t>(1, length - 1)(random);
  // Cut inside its first record, it is no stream, and nothing changes.
  auto refused = sendTo(*source, "two", "one", cut, at);
  if ((refused != SystemCallError::kBadFormat) && (refused != SystemCallError::kInvalid)) {
    return fail("a stream cut short after " + std::to_string(at) + " bytes was not refused");
  }
  if (sendTo(*source, "two", "one", cut) != SystemCallError::kSuccess) {
    return fail("receiving a stream cut short again failed");
  }
  received = {};
  why = readReceived(cut, received);
  if (why.empty()) {
    why = compareWalks(two, received);
  }
  if (!why.empty()) {
    return fail("after a stream cut short: " + why);
  }

  printf("Sending %llu: %zu name(s) sent, %zu then, %zu stop(s) received again.\n",
         static_cast<unsigned long long>(seed), one.names.size(), two.names.size(), stops);
  return true;
}

// A file's contents as runSparse expects them: its length, and each block that is not zeros.
struct SparseFile {
  uint64_t size = 0;
  std::map<uint64_t, Bytes> blocks;

  bool operator==(const SparseFile &) const = default;
};
using SparseState = std::map<std::string, SparseFile>;

// Files far longer than the volume, as a virtual machine's disk image is: written in places far
// apart, punched, shortened past what was written and lengthened again, cloned, converted to a key
// and back to the clear, and let go of, in phases each ended by a commit. Every stop of a phase
// must read as the phase before it or as the one it ends. Read only at the blocks written, their
// neighbors and a few holes, since reading the files whole would take two terabytes. Written in
// more places than a loaded file holds the pointers of, so the commits let go of them, and what
// comes after reads them back.
bool runSparse(const Options &options, uint64_t seed) {
  constexpr uint64_t kLength = uint64_t{1} << 40;
  constexpr uint64_t kBlocks = kLength / kBlock;
  std::mt19937_64 random(seed ^ 0x5ba25e);
  uint64_t clock = 1800000000;
  TheLog.lines.clear();
  auto fail = [&](const std::string &why) {
    fprintf(stderr, "Sparse %llu: %s\n", static_cast<unsigned long long>(seed), why.c_str());
    for (const auto &line : TheLog.lines) {
      fprintf(stderr, "  %s\n", line.c_str());
    }
    return false;
  };
  auto bytes = [&]() {
    Bytes made(kBlock);
    for (auto &byte : made) {
      byte = static_cast<uint8_t>(random() | 1);
    }
    return made;
  };

  // Where each state is read: every block any state holds, the blocks either side, the last block
  // and a few far from anything.
  std::set<uint64_t> samples{0, kBlocks - 1};
  for (int far = 0; far < 8; ++far) {
    samples.insert(std::uniform_int_distribution<uint64_t>(0, kBlocks - 1)(random));
  }
  auto sample = [&](const SparseState &state) {
    for (const auto &[name, file] : state) {
      for (const auto &[index, block] : file.blocks) {
        samples.insert(index);
        samples.insert(index + 1);
        if (index) {
          samples.insert(index - 1);
        }
      }
    }
  };

  // Whether a mounted volume reads as a state at every sample.
  auto reads = [&](Mounted &mounted, const SparseState &state, std::string &why) {
    std::vector<Entry> listed;
    if (!succeeds(mounted.executor,
                  mounted.format.list(mounted.reader, mounted.format.root(), listed))) {
      why = "listing the root failed";
      return false;
    }
    for (const auto &[name, file] : state) {
      auto entry = std::find_if(listed.begin(), listed.end(),
                                [&](const Entry &listed) { return listed.name == name; });
      if (entry == listed.end()) {
        why = name + " is missing";
        return false;
      }
      if (entry->size != file.size) {
        why = name + " is " + std::to_string(entry->size) + " bytes long";
        return false;
      }
      Bytes zeros(kBlock, 0);
      for (auto index : samples) {
        if (index * kBlock >= file.size) {
          break;
        }
        Bytes read;
        if (!mounted.readAt(entry->inode, index * kBlock, kBlock, read)) {
          why = "reading block " + std::to_string(index) + " of " + name + " failed";
          return false;
        }
        auto known = file.blocks.find(index);
        if (read != ((known != file.blocks.end()) ? known->second : zeros)) {
          why = "block " + std::to_string(index) + " of " + name + " reads otherwise";
          return false;
        }
      }
    }
    return true;
  };

  MemoryDevice device(kBlock, emptyVolume());
  Mounted mounted(device);
  if (!mounted.mount()) {
    return fail("the empty volume did not mount");
  }
  auto &format = mounted.format;
  auto &reader = mounted.reader;
  auto &executor = mounted.executor;
  auto root = format.root();
  std::map<std::string, Entry> files;
  auto place = [&](const std::string &name) { return Place{root, name, files.at(name).inode}; };

  SparseState state;
  size_t stops = 0;

  // Runs a phase from the state it starts at to the one it ends at, and checks every stop of it.
  auto phase = [&](const std::string &name, const std::function<bool()> &change) {
    auto before = state;
    auto image = device.contents();
    device.events().clear();
    device.record(true);
    auto ok = change() && finish(executor, format.commit(reader));
    device.record(false);
    if (!ok) {
      return fail(name + " failed");
    }
    sample(before);
    sample(state);

    std::string why;
    if (!reads(mounted, state, why)) {
      return fail("after " + name + ", " + why);
    }

    const auto &events = device.events();
    auto all = stopsOf(events, options, seed);
    for (size_t index = 0; index < all.size(); ++index) {
      MemoryDevice copy(kBlock, stopped(image, events, all[index]));
      Mounted again(copy);
      again.key = mounted.key;
      std::string first;
      std::string second;
      if (!again.mount()) {
        return fail(name + ", " + all[index].describe() + ": the volume did not mount");
      }
      if (!reads(again, state, first) && !reads(again, before, second)) {
        return fail(name + ", " + all[index].describe() + ": " + first + "; or " + second);
      }
    }
    stops += all.size();
    return true;
  };

  // Two files a terabyte long on a volume of a few megabytes, which hold nothing yet.
  for (const auto *name : {"Disk", "Copy"}) {
    Entry entry;
    if (!succeeds(executor, format.create(reader, root, name, false, 0644, ++clock, entry)) ||
        !succeeds(executor, format.truncate(reader, Place{root, name, entry.inode}, kLength,
                                            ++clock, entry))) {
      return fail(std::string("making ") + name + " failed");
    }
    files[name] = entry;
    state[name].size = kLength;
  }
  if (!finish(executor, format.commit(reader))) {
    return fail("the first commit failed");
  }

  // Blocks far apart and side by side, the first and the last, a node's worth apart and two.
  auto write = [&](const std::string &name, uint64_t index) {
    auto block = bytes();
    if (!writeDirect(mounted, place(name), index * kBlock, block, ++clock)) {
      return false;
    }
    state[name].blocks[index] = std::move(block);
    return true;
  };
  if (!phase("writing", [&] {
        std::vector<uint64_t> at{0, 1, kBlocks - 1, 128, 128 * 128, 128 * 128 + 1};
        for (int far = 0; far < 40; ++far) {
          auto index = std::uniform_int_distribution<uint64_t>(0, kBlocks - 2)(random);
          at.push_back(index);
          at.push_back(index + 1);
        }
        return std::all_of(at.begin(), at.end(),
                           [&](uint64_t index) { return write("Disk", index); });
      })) {
    return false;
  }

  // Punched: one block, and a range over holes and data. Then shortened to part way into a block
  // written, which keeps that block's start, and lengthened again before the commit, so what was
  // past the shorter end reads as zeros. Then one block written past where it was cut.
  if (!phase("punching and shortening", [&] {
        auto &disk = state["Disk"];
        auto punch = [&](uint64_t first, uint64_t count) {
          Entry entry;
          if (!finish(executor, format.punch(reader, place("Disk"), first * kBlock, count * kBlock,
                                             ++clock, entry))) {
            return false;
          }
          disk.blocks.erase(disk.blocks.lower_bound(first), disk.blocks.lower_bound(first + count));
          return true;
        };
        if (!punch(1, 1) || !punch(100, 128 * 128)) {
          return false;
        }

        auto cut = std::next(disk.blocks.begin(), static_cast<long>(disk.blocks.size() / 2))->first;
        auto length = cut * kBlock + 100;
        Entry entry;
        if (!succeeds(executor, format.truncate(reader, place("Disk"), length, ++clock, entry)) ||
            !succeeds(executor, format.truncate(reader, place("Disk"), kLength, ++clock, entry))) {
          return false;
        }
        disk.blocks.erase(disk.blocks.upper_bound(cut), disk.blocks.end());
        std::fill(disk.blocks[cut].begin() + 100, disk.blocks[cut].end(), 0);
        return write("Disk", std::min(cut + 1000, kBlocks - 1));
      })) {
    return false;
  }

  if (!phase("cloning", [&] {
        Entry entry;
        if (!finish(executor, format.clone(reader, place("Disk"), place("Copy"), ++clock, entry))) {
          return false;
        }
        state["Copy"] = state["Disk"];
        return true;
      })) {
    return false;
  }

  // Every block of both rewritten under a key, and then in the clear again, which the stops between
  // read with that key.
  uint8_t key[desktop::filesystem::desktopfs::kCipherKeySize];
  for (auto &byte : key) {
    byte = static_cast<uint8_t>(random());
  }
  mounted.key = key;
  for (uint16_t generation : {1, 0}) {
    if (!phase(generation ? "converting to a key" : "converting to the clear", [&] {
          if (!finish(executor, format.convert(reader, generation, generation ? key : nullptr,
                                               generation ? sizeof(key) : 0)) ||
              !finish(executor, format.convertPass(reader))) {
            return false;
          }
          Encryption encryption;
          return format.encryption(encryption) && !encryption.converting &&
                 (encryption.key == generation);
        })) {
      return false;
    }
  }

  // Every block of one given up by a punch of the whole length, and the other shortened to nothing,
  // after which a repair finds nothing held that nothing names.
  if (!phase("letting go", [&] {
        Entry entry;
        if (!finish(executor, format.punch(reader, place("Disk"), 0, kLength, ++clock, entry)) ||
            !succeeds(executor, format.truncate(reader, place("Copy"), 0, ++clock, entry))) {
          return false;
        }
        state["Disk"].blocks.clear();
        state["Copy"] = {};
        return true;
      })) {
    return false;
  }

  MemoryDevice copy(kBlock, device.contents());
  Mounted repaired(copy);
  ScrubReport report;
  if (!finish(repaired.executor, repaired.reader.describe()) ||
      !finish(repaired.executor, repaired.format.repair(repaired.reader, false, report))) {
    return fail("repairing the volume failed");
  }
  if (report.fellBack || report.freed || report.claimed || report.numbers || report.reattached ||
      report.holes || report.damaged) {
    return fail("repair found work: freed " + std::to_string(report.freed) + ", claimed " +
                std::to_string(report.claimed) + ", holes " + std::to_string(report.holes) +
                ", damaged " + std::to_string(report.damaged));
  }

  printf("Sparse %llu: %zu stop(s) checked.\n", static_cast<unsigned long long>(seed), stops);
  return true;
}

// A volume near full, written as the library writes one: writes accepted with allocate(), and
// written back later or in a commit, among files shortened and snapshots taken and forgotten, from
// a different number of blocks in use each time. Every write accepted must have a block to go to
// when it is written back, since the program that made it has been told it succeeded, and every
// commit must have what it needs.
bool runFull(const Options &options, uint64_t seed) {
  std::mt19937_64 random(seed ^ 0xf0112e55);
  uint64_t clock = 1800000000;
  TheLog.lines.clear();
  std::vector<std::string> steps;
  auto fail = [&](const std::string &why) {
    fprintf(stderr, "Full %llu: %s\n", static_cast<unsigned long long>(seed), why.c_str());
    for (const auto &step : steps) {
      fprintf(stderr, "  %s\n", step.c_str());
    }
    for (const auto &line : TheLog.lines) {
      fprintf(stderr, "  %s\n", line.c_str());
    }
    return false;
  };
  auto between = [&](uint64_t least, uint64_t most) {
    return std::uniform_int_distribution<uint64_t>(least, most)(random);
  };

  MemoryDevice device(kBlock, emptyVolume());
  Mounted mounted(device);
  if (!mounted.mount()) {
    return fail("the empty volume did not mount");
  }
  auto &format = mounted.format;
  auto &reader = mounted.reader;
  auto &executor = mounted.executor;
  auto root = format.root();

  // What a file holds, each block all one byte, and the blocks accepted and not written back.
  struct File {
    std::string name;
    Entry entry;
    uint64_t blocks = 0;
    std::map<uint64_t, uint8_t> holds;
    std::map<uint64_t, uint8_t> accepted;
  };
  std::vector<File> files(3);
  files[0].name = "Filler";
  files[1].name = "Dense";
  files[2].name = "Sparse";
  auto place = [&](const File &file) { return Place{root, file.name, file.entry.inode}; };
  auto resize = [&](File &file, uint64_t blocks) {
    if (!succeeds(executor,
                  format.truncate(reader, place(file), blocks * kBlock, ++clock, file.entry))) {
      return false;
    }
    file.blocks = blocks;
    file.holds.erase(file.holds.lower_bound(blocks), file.holds.end());
    file.accepted.erase(file.accepted.lower_bound(blocks), file.accepted.end());
    return true;
  };

  // Everything accepted of a file, in order, in the runs the format places.
  auto writeBack = [&](File &file) {
    while (!file.accepted.empty()) {
      auto first = file.accepted.begin()->first;
      uint64_t count = 0;
      for (auto at = file.accepted.begin();
           (at != file.accepted.end()) && (at->first == first + count) && (count < 16); ++at) {
        ++count;
      }
      auto where =
          finish(executor, format.place(reader, file.entry.inode, first * kBlock, count * kBlock));
      auto buffer = finish(executor, reader.claim());
      count = std::min(count, where.length / kBlock);
      if (!where.block || !count || !buffer) {
        return false;
      }
      for (uint64_t at = 0; at < count; ++at) {
        memset(buffer.data() + at * kBlock, file.accepted.at(first + at), kBlock);
      }
      if (!finish(executor,
                  reader.writeFrom(where.block, static_cast<uint32_t>(count), buffer, 0)) ||
          !finish(executor, format.wrote(reader, file.entry.inode, first * kBlock, buffer.data(),
                                         count * kBlock))) {
        return false;
      }
      for (uint64_t at = 0; at < count; ++at) {
        file.holds[first + at] = file.accepted.at(first + at);
        file.accepted.erase(first + at);
      }
    }
    return true;
  };
  auto accept = [&](File &file, uint64_t first, uint64_t count) {
    Entry entry;
    if (!finish(executor, format.allocate(reader, place(file), first * kBlock, count * kBlock,
                                          ++clock, entry))) {
      return false;
    }
    for (uint64_t at = 0; at < count; ++at) {
      file.accepted[first + at] = static_cast<uint8_t>(between(1, 255));
    }
    return true;
  };

  constexpr uint64_t kSparseBlocks = uint64_t{1} << 28;
  for (auto &file : files) {
    if (!succeeds(executor,
                  format.create(reader, root, file.name, false, 0644, ++clock, file.entry))) {
      return fail("making " + file.name + " failed");
    }
  }
  Space space;
  if (!resize(files[2], kSparseBlocks) || !finish(executor, format.space(reader, space))) {
    return fail("setting up failed");
  }

  // Leaves room for a few hundred blocks, and never the same.
  auto filled = space.freeBlocks - std::min(space.freeBlocks, between(100, 700));
  if (!resize(files[0], filled)) {
    return fail("sizing the filler failed");
  }
  for (uint64_t at = 0; at < filled; at += 16) {
    if (!accept(files[0], at, std::min<uint64_t>(16, filled - at)) || !writeBack(files[0])) {
      return fail("writing the filler failed");
    }
  }
  if (!finish(executor, format.commit(reader))) {
    return fail("committing the filler failed");
  }

  auto snapshots = 0;
  auto held = false;
  size_t refused = 0;
  for (uint64_t step = 0; step < options.operations; ++step) {
    auto &file = files[between(1, 2)];
    auto dense = &file == &files[1];
    auto what = between(0, 99);
    if (what < 55) {
      // Written until a hundred or so blocks are accepted, or no more are.
      steps.push_back("writes to " + file.name);
      auto left = between(1, 300);
      auto first = dense ? (between(0, 1) ? file.blocks : 0) : between(0, kSparseBlocks - 4096);
      while (left) {
        auto count = std::min(left, between(1, dense ? 16 : 3));
        auto length = file.blocks;
        if ((first + count > file.blocks) && !resize(file, first + count)) {
          break;
        }
        if (!accept(file, first, count)) {
          steps.push_back("  refused at " + std::to_string(first) + ", " + std::to_string(count) +
                          " block(s)");
          ++refused;
          if ((file.blocks != length) && !resize(file, length)) {
            return fail("restoring a length failed");
          }
          break;
        }
        left -= count;
        first += count + (dense ? 0 : between(0, 200));
        if (first + 16 > kSparseBlocks) {
          break;
        }
      }
    } else if (what < 70) {
      steps.push_back("writes " + file.name + " back");
      if (!writeBack(file)) {
        return fail("what was accepted of " + file.name + " had nowhere to go");
      }
    } else if (what < 80) {
      steps.push_back("commits all");
      for (auto &each : files) {
        if (!writeBack(each)) {
          return fail("what was accepted of " + each.name + " had nowhere to go");
        }
      }
      if (!finish(executor, format.commit(reader))) {
        return fail("a commit failed");
      }
    } else if (what < 85) {
      steps.push_back("commits alone");
      if (!finish(executor, format.commit(reader))) {
        return fail("a commit failed");
      }
    } else if (what < 92) {
      steps.push_back("shortens Dense");
      if (!resize(files[1], between(0, 1) ? 0 : between(0, files[1].blocks))) {
        return fail("shortening failed");
      }
    } else if (!held) {
      auto answer =
          finish(executor, format.snapshot(reader, "s" + std::to_string(++snapshots), ++clock));
      held = answer == SystemCallError::kSuccess;
      steps.push_back(held ? "takes a snapshot" : "is refused a snapshot");
    } else {
      steps.push_back("forgets the snapshot");
      if (finish(executor, format.forgetSnapshot(reader, "s" + std::to_string(snapshots))) !=
          SystemCallError::kSuccess) {
        return fail("forgetting a snapshot failed");
      }
      held = false;
    }
  }

  for (auto &file : files) {
    if (!writeBack(file)) {
      return fail("what was accepted of " + file.name + " had nowhere to go at the end");
    }
  }
  if (!finish(executor, format.commit(reader))) {
    return fail("the last commit failed");
  }

  // And it all reads back from the volume mounted again.
  MemoryDevice copy(kBlock, device.contents());
  Mounted again(copy);
  if (!again.mount()) {
    return fail("the volume did not mount again");
  }
  for (const auto &file : files) {
    for (const auto &[index, value] : file.holds) {
      Bytes read;
      if (!again.readAt(file.entry.inode, index * kBlock, kBlock, read) ||
          (read != Bytes(kBlock, value))) {
        return fail("block " + std::to_string(index) + " of " + file.name + " reads otherwise");
      }
    }
  }

  if (options.verbose) {
    printf("Full %llu: %zu write(s) refused.\n", static_cast<unsigned long long>(seed), refused);
  }
  return true;
}

bool parse(int argc, char **argv, Options &options) {
  for (int at = 1; at < argc; ++at) {
    std::string argument = argv[at];
    auto value = [&](uint64_t &into) {
      if (at + 1 >= argc) {
        return false;
      }
      into = strtoull(argv[++at], nullptr, 0);
      return true;
    };
    uint64_t only = 0;
    if (argument == "--seed") {
      if (!value(options.seed)) {
        return false;
      }
    } else if (argument == "--random") {
      options.seed = std::random_device()();
    } else if (argument == "--workloads") {
      if (!value(options.workloads)) {
        return false;
      }
    } else if (argument == "--operations") {
      if (!value(options.operations)) {
        return false;
      }
    } else if (argument == "--subsets") {
      if (!value(options.subsets)) {
        return false;
      }
    } else if (argument == "--only") {
      if (!value(only)) {
        return false;
      }
      options.only = static_cast<int64_t>(only);
    } else if (argument == "--keep") {
      if (at + 1 >= argc) {
        return false;
      }
      options.keep = argv[++at];
    } else if (argument == "--verbose") {
      options.verbose = true;
    } else if (argument == "--send") {
      options.send = true;
    } else if (argument == "--grow") {
      options.grow = true;
    } else if (argument == "--sparse") {
      options.sparse = true;
    } else if (argument == "--full") {
      options.full = true;
    } else {
      return false;
    }
  }
  return true;
}
} // namespace

int main(int argc, char **argv) {
  Options options;
  if (!parse(argc, argv, options)) {
    fprintf(stderr, "usage: desktopfs-crashpoints [--seed N | --random] [--workloads N] "
                    "[--operations N] [--subsets N] [--only STOP] [--keep DIRECTORY] [--verbose] "
                    "[--send | --grow | --sparse | --full]\n");
    return 2;
  }
  base::setHostLogSink(Log::sink, &TheLog);

  auto passed = true;
  for (uint64_t workload = 0; workload < options.workloads; ++workload) {
    auto seed = options.seed + workload;
    passed = (options.send     ? runSending(options, seed)
              : options.grow   ? runGrowing(options, seed)
              : options.sparse ? runSparse(options, seed)
              : options.full   ? runFull(options, seed)
                               : runWorkload(options, seed)) &&
             passed;
  }
  return passed ? 0 : 1;
}
