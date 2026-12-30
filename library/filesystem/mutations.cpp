/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Mounting volumes that were changed on purpose
 *   Desktop File System Library
 **********************************************************/
#include <algorithm>
#include <base-cpp/host.h>
#include <desktopfs/desktopformat.h>
#include <fatfs/fatformat.h>
#include <filesystem/memorydevice.h>
#include <map>
#include <random>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// A mutation fuzzer for the formats that read volumes a person can plug in: it makes a volume with
// files on it through the format's own code, changes a few of its bytes, and has the format mount
// it, read everything on it, change it and repair it. Each case runs in a process of its own, so a
// fault, an assertion or a hang is that case's result. See fuzzing.md#volume-mutations.
namespace desktop::filesystem {
namespace {
using Bytes = std::vector<uint8_t>;

constexpr uint64_t kPage = 4096;

} // namespace

// Whether the machine is on mains power, which the format asks the Power service before a scrub of
// its own. Here it always is.
base::Async<bool> DesktopFormat::onMains(Reader &reader) {
  (void)reader;
  co_return true;
}

namespace {
// An operation that suspended and that nothing here can resume, since the device answers at once:
// on the system it would never finish.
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

// How a case ended, as its process's exit code.
enum Outcome : int { kExercised = 0, kRefused = 10, kStuck = 11 };

// A format mounted over a device.
template <typename Kind> struct Mounted {
  explicit Mounted(MemoryDevice &device) : reader(executor, device.handle()) {}

  base::Executor executor;
  Reader reader;
  Kind format;

  bool mount() {
    return finish(executor, reader.describe()) && finish(executor, format.probe(reader)) &&
           !format.locked() && finish(executor, format.verify(reader));
  }
};

// Writes a file's bytes from its start as the library does: its length set, the range allocated,
// then each run placed or found, written and reported written. `file` ends as the file is known
// afterwards.
template <typename Kind>
bool writeFile(Mounted<Kind> &mounted, Place &file, const Bytes &bytes, uint64_t when) {
  auto &format = mounted.format;
  auto &reader = mounted.reader;
  auto &executor = mounted.executor;
  Entry entry;
  if (!succeeds(executor, format.truncate(reader, file, bytes.size(), when, entry))) {
    return false;
  }
  file.inode = entry.inode;
  if (bytes.empty()) {
    return true;
  }
  if (!finish(executor, format.allocate(reader, file, 0, bytes.size(), when, entry))) {
    return false;
  }
  file.inode = entry.inode;

  // Whole pages where the format is told of each page written, and otherwise whole blocks, which
  // is as far as the file's allocation is sure to reach.
  auto unit = format.places() ? kPage : uint64_t{reader.blockSize()};
  Bytes plain((bytes.size() + unit - 1) / unit * unit, 0);
  std::copy(bytes.begin(), bytes.end(), plain.begin());
  for (uint64_t moved = 0; moved < plain.size();) {
    auto where =
        format.places()
            ? finish(executor, format.place(reader, file.inode, moved, plain.size() - moved))
            : finish(executor, format.extent(reader, file.inode, moved));
    auto buffer = finish(executor, reader.claim());
    auto chunk =
        std::min<uint64_t>({where.length, plain.size() - moved, buffer ? buffer.size() : 0});
    chunk -= chunk % reader.blockSize();
    if (!where.block || !chunk) {
      return false;
    }
    memcpy(buffer.data(), plain.data() + moved, chunk);
    if (!finish(executor,
                reader.writeFrom(where.block, static_cast<uint32_t>(chunk / reader.blockSize()),
                                 buffer, 0))) {
      return false;
    }
    if (format.places()) {
      for (uint64_t told = 0; told + kPage <= chunk; told += kPage) {
        if (!finish(executor, format.wrote(reader, file.inode, moved + told,
                                           plain.data() + moved + told, kPage))) {
          return false;
        }
      }
    }
    moved += chunk;
  }
  return true;
}

// How much of a changed volume one case reads, so that a directory that holds itself, or a length
// of 4 GB over a chain that loops, ends the walk rather than the case.
struct Budget {
  size_t entries = 4000;
  uint64_t bytes = 32ull * 1024 * 1024;
  static constexpr int kDepth = 20;
  static constexpr uint64_t kFile = 2 * 1024 * 1024;
};

// Reads up to Budget::kFile bytes of a file as the library fills its cache: each run found, read
// and checked.
template <typename Kind> void readFile(Mounted<Kind> &mounted, const Entry &entry, Budget &budget) {
  auto &executor = mounted.executor;
  auto block = uint64_t{mounted.reader.blockSize()};
  auto size = std::min({entry.size, Budget::kFile, budget.bytes});
  size = (size + block - 1) / block * block;
  budget.bytes -= std::min(budget.bytes, size);
  for (uint64_t offset = 0; offset < size;) {
    auto buffer = finish(executor, mounted.reader.claim());
    if (!buffer) {
      return;
    }
    auto length = std::min<uint64_t>(buffer.size() / block * block, size - offset);
    std::vector<Reader::Segment> segments;
    uint64_t done = 0;
    while (done < length) {
      auto where =
          finish(executor, mounted.format.extent(mounted.reader, entry.inode, offset + done));
      if (!where.length) {
        break;
      }
      auto blocks = std::max<uint64_t>(1, std::min<uint64_t>(where.length, length - done) / block);
      if (where.block) {
        segments.push_back({where.block, static_cast<uint32_t>(blocks), done, where.key});
      }
      done += blocks * block;
    }
    if (!done) {
      return;
    }
    if (!segments.empty() &&
        (!finish(executor, mounted.reader.readSegments(segments, buffer)) ||
         !finish(executor, mounted.format.checkRead(mounted.reader, entry.inode, offset, segments,
                                                    buffer.data())))) {
      return;
    }
    offset += done;
  }
}

// Lists a directory and everything below it, reading each file and link, and gives back the
// entries of this one.
template <typename Kind>
std::vector<Entry> walk(Mounted<Kind> &mounted, Inode directory, int depth, Budget &budget) {
  std::vector<Entry> entries;
  if (!succeeds(mounted.executor, mounted.format.list(mounted.reader, directory, entries))) {
    return {};
  }
  for (const auto &entry : entries) {
    if (!budget.entries) {
      break;
    }
    --budget.entries;
    if (entry.directory()) {
      if (depth < Budget::kDepth) {
        walk(mounted, entry.inode, depth + 1, budget);
      }
    } else if (entry.symlink()) {
      std::string target;
      (void)finish(mounted.executor, mounted.format.readLink(mounted.reader, entry.inode, target));
    } else {
      readFile(mounted, entry, budget);
    }
  }
  return entries;
}

// What every seed volume holds: folders inside folders, a folder with enough names to take several
// blocks, files of no length, less than a block, a block and many, long names, and a link where
// the format has them. Gives back what could not be made, or nothing.
template <typename Kind> std::string populate(Mounted<Kind> &mounted) {
  auto &format = mounted.format;
  auto &reader = mounted.reader;
  auto &executor = mounted.executor;
  uint64_t when = 1700000000;
  auto root = format.root();

  auto folder = [&](Inode in, const std::string &name, Entry &made) {
    return succeeds(executor, format.create(reader, in, name, true, 0755, ++when, made));
  };
  auto file = [&](Inode in, const std::string &name, size_t length) {
    Entry made;
    if (!succeeds(executor, format.create(reader, in, name, false, 0644, ++when, made))) {
      return false;
    }
    Bytes bytes(length);
    for (size_t at = 0; at < length; ++at) {
      bytes[at] = static_cast<uint8_t>(at * 31 + length);
    }
    Place place{in, name, made.inode};
    return writeFile(mounted, place, bytes, ++when);
  };

  Entry documents, nested, deep, many;
  if (!folder(root, "Documents", documents) || !folder(documents.inode, "Nested", nested) ||
      !folder(root, "Many", many)) {
    return "a folder";
  }
  if (!file(root, "empty", 0) || !file(root, "small.txt", 100) || !file(root, "block.bin", kPage)) {
    return "a file of a block or less";
  }
  if (!file(documents.inode, "large.bin", 96 * 1024) ||
      !file(documents.inode, "A long name with spaces and accents \xc3\xa9\xc3\xa0\xc3\xbc.text",
            5000) ||
      !file(nested.inode, "inner.dat", 3 * kPage + 17)) {
    return "a file of several blocks";
  }
  auto at = root;
  for (auto name : {"a", "b", "c", "d", "e"}) {
    if (!folder(at, name, deep)) {
      return "a folder in a folder";
    }
    at = deep.inode;
  }
  if (!file(at, "bottom", 600)) {
    return "a file in the deepest folder";
  }
  for (int index = 0; index < 150; ++index) {
    if (!file(many.inode, "entry number " + std::to_string(index) + ".item", index % 5 ? 0 : 700)) {
      return "one of many files";
    }
  }
  if (format.links()) {
    Entry link;
    if (!succeeds(executor,
                  format.createLink(reader, root, "link", "/Documents/large.bin", ++when, link))) {
      return "a link";
    }
  }
  return (finish(executor, format.commit(reader)) && finish(executor, reader.flush()))
             ? std::string()
             : std::string("a commit");
}

// What a program does to a volume once it is mounted, after it was read whole: makes a folder and
// a file, writes the file, renames it, shortens and lengthens a file that was there, removes
// another, and commits. Whether each works is not judged: on a changed volume any may fail.
template <typename Kind>
void change(Mounted<Kind> &mounted, const std::vector<Entry> &listed, std::mt19937_64 &random) {
  auto &format = mounted.format;
  auto &reader = mounted.reader;
  auto &executor = mounted.executor;
  uint64_t when = 1800000000;
  auto root = format.root();

  Entry made, written;
  if (succeeds(executor, format.create(reader, root, "Added", true, 0755, ++when, made)) &&
      succeeds(executor,
               format.create(reader, made.inode, "new.bin", false, 0644, ++when, written))) {
    Place place{made.inode, "new.bin", written.inode};
    (void)writeFile(mounted, place, Bytes(3 * kPage + 5, 0x5a), ++when);
    Entry renamed;
    Inode displaced = 0;
    (void)succeeds(executor, format.rename(reader, made.inode, "new.bin", root, "moved.bin", false,
                                           renamed, displaced));
  }
  for (int tries = 0; (tries < 4) && !listed.empty(); ++tries) {
    const auto &entry = listed[random() % listed.size()];
    Place place{root, entry.name, entry.inode};
    Entry after;
    switch (random() % 4) {
    case 0:
      if (!entry.directory() && !entry.symlink()) {
        (void)succeeds(executor,
                       format.truncate(reader, place, random() % 3 ? 0 : 5 * kPage, ++when, after));
      }
      break;
    case 1:
      (void)succeeds(executor, format.remove(reader, root, entry.name));
      break;
    case 2:
      (void)succeeds(executor, format.setModified(reader, place, ++when, after));
      break;
    default: {
      Inode displaced = 0;
      (void)succeeds(executor,
                     format.rename(reader, root, entry.name, root,
                                   "renamed " + std::to_string(tries), false, after, displaced));
    }
    }
  }
  Space space;
  (void)finish(executor, format.space(reader, space));
  (void)finish(executor, format.commit(reader));
  (void)finish(executor, reader.flush());
}

// A volume to change: its bytes, and the blocks that hold something, those the harness wrote as
// file data apart from those the format wrote for itself.
struct Seed {
  uint32_t blockSize = 0;
  Bytes image;
  std::vector<uint64_t> structure;
  std::vector<uint64_t> data;

  // The blocks holding the same bytes as each block of `structure`, itself included: a mirrored
  // block and its copy, the two allocation tables.
  std::map<uint64_t, std::vector<uint64_t>> twins;
};

template <typename Kind> Seed seedOf(uint32_t blockSize, Bytes empty, const char *name) {
  Seed seed;
  seed.blockSize = blockSize;
  MemoryDevice device(blockSize, std::move(empty));
  device.record(true);
  {
    Mounted<Kind> mounted(device);
    auto missing = mounted.mount() ? populate(mounted) : std::string("a mounted volume");
    if (!missing.empty()) {
      fprintf(stderr, "volume-mutations: the %s volume to change could not be made: %s failed.\n",
              name, missing.c_str());
      exit(1);
    }
  }
  seed.image = device.contents();

  // Blocks of an empty volume count too: the boot block, the superblock, the checkpoints.
  std::vector<bool> held(seed.image.size() / blockSize);
  for (uint64_t block = 0; block < held.size(); ++block) {
    const auto *at = seed.image.data() + block * blockSize;
    held[block] = std::any_of(at, at + blockSize, [](uint8_t byte) { return byte != 0; });
  }
  // File data is every block whose bytes are the pattern populate() writes; told apart by content,
  // since the format decides where they go.
  std::map<std::string, std::vector<uint64_t>> same;
  for (uint64_t block = 0; block < held.size(); ++block) {
    if (!held[block]) {
      continue;
    }
    const auto *at = seed.image.data() + block * blockSize;
    auto patterned = true;
    for (uint32_t byte = 2; (byte < blockSize) && patterned; ++byte) {
      patterned = static_cast<uint8_t>(at[byte] - at[byte - 1]) == 31 || (at[byte] == 0);
    }
    (patterned ? seed.data : seed.structure).push_back(block);
    if (!patterned) {
      same[std::string(reinterpret_cast<const char *>(at), blockSize)].push_back(block);
    }
  }
  for (const auto &[bytes, blocks] : same) {
    for (auto block : blocks) {
      seed.twins[block] = blocks;
    }
  }
  return seed;
}

Seed fatSeed() {
  // The fewest blocks of 512 bytes that hold FAT32's least number of clusters, with room to write.
  constexpr uint64_t kBlocks = 72000;
  uint8_t label[fat::kLabelSize];
  fat::EmptyVolume layout;
  if (!fat::encodeLabel("MUTATED", label) ||
      !layout.layout(512, kBlocks, 0, label, 0x12345678, 1700000000)) {
    fprintf(stderr, "volume-mutations: no FAT volume fits %llu blocks.\n",
            static_cast<unsigned long long>(kBlocks));
    exit(1);
  }
  Bytes image(kBlocks * 512, 0);
  for (uint64_t at = 0; at < layout.used(); ++at) {
    layout.fill(at, image.data() + at * 512);
  }
  return seedOf<FatFormat>(512, std::move(image), "FAT");
}

Seed desktopfsSeed() {
  constexpr uint64_t kBlocks = 2048;
  uint8_t uuid[desktopfs::kUuidSize] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  desktopfs::EmptyVolume layout;
  if (!layout.layout(kBlocks, "Mutated", uuid, 1700000000)) {
    fprintf(stderr, "volume-mutations: no desktopfs volume fits %llu blocks.\n",
            static_cast<unsigned long long>(kBlocks));
    exit(1);
  }
  Bytes image(kBlocks * desktopfs::kBlockSize, 0);
  for (const auto &[first, end] : layout.runs()) {
    for (auto at = first; at < end; ++at) {
      layout.fill(at, image.data() + at * desktopfs::kBlockSize);
    }
  }
  return seedOf<DesktopFormat>(desktopfs::kBlockSize, std::move(image), "desktopfs");
}

// Values that sit at the edges of what a field may hold.
uint64_t interesting(std::mt19937_64 &random, uint64_t blocks) {
  const uint64_t values[] = {
      0,          1,          2,          0x7f,       0x80,         0xff,
      0x100,      0x7fff,     0x8000,     0xffff,     0x10000,      0x7fffffff,
      0x80000000, 0xffffffff, 0x0ffffff7, 0x0ffffff8, 0x0fffffff,   blocks,
      blocks - 1, blocks + 1, blocks * 2, 4096,       ~uint64_t{0}, ~uint64_t{0} >> 1};
  return values[random() % (sizeof(values) / sizeof(values[0]))];
}

// One change to one block's bytes.
void mutateBlock(uint8_t *block, uint32_t size, const Seed &seed, std::mt19937_64 &random) {
  // Most often where the block holds something: the rest of a block of records is zeroes that
  // nothing reads.
  auto at = static_cast<uint32_t>(random() % size);
  for (int tries = 0; (tries < 8) && !block[at] && (random() % 8 != 0); ++tries) {
    at = static_cast<uint32_t>(random() % size);
  }
  switch (random() % 8) {
  case 0:
    block[at] ^= static_cast<uint8_t>(1u << (random() % 8));
    break;
  case 1:
    block[at] = static_cast<uint8_t>(interesting(random, 0));
    break;
  case 2:
  case 3: {
    // A field of 2, 4 or 8 bytes, where fields are: on its own alignment.
    auto width = 2u << (random() % 3);
    at = at / width * width;
    auto value = interesting(random, seed.image.size() / seed.blockSize);
    memcpy(block + at, &value, std::min(width, size - at));
    break;
  }
  case 4: {
    // A field a little more or less than it was.
    auto width = 1u << (random() % 4);
    at = at / width * width;
    uint64_t value = 0;
    memcpy(&value, block + at, std::min(width, size - at));
    value += (random() % 2) ? (random() % 16) + 1 : ~(random() % 16);
    memcpy(block + at, &value, std::min(width, size - at));
    break;
  }
  case 5: {
    // Bytes from elsewhere on the volume, as a record that names another's blocks.
    auto from = seed.structure[random() % seed.structure.size()];
    auto length = std::min<uint32_t>(4u << (random() % 6), size - at);
    auto offset = (random() % (size - length + 1)) / 4 * 4;
    memcpy(block + at, seed.image.data() + from * size + offset, length);
    break;
  }
  case 6: {
    // Another block's contents whole, as a misdirected write leaves.
    auto from = seed.structure[random() % seed.structure.size()];
    memcpy(block, seed.image.data() + from * size, size);
    break;
  }
  default:
    memset(block + at, (random() % 2) ? 0 : 0xff,
           std::min<uint32_t>(1u << (random() % 10), size - at));
    break;
  }
}

// Where a desktopfs block keeps the check of itself, with that field read as zero: the superblock
// and the checkpoints do. None if it keeps none.
std::optional<size_t> ownCheck(const uint8_t *block) {
  for (size_t at = 0; at + 16 <= desktopfs::kBlockSize; at += 8) {
    uint8_t copy[desktopfs::kBlockSize];
    memcpy(copy, block, sizeof(copy));
    memset(copy + at, 0, 16);
    auto check = desktopfs::check(copy);
    if ((memcmp(block + at, &check.low, 8) == 0) && (memcmp(block + at + 8, &check.high, 8) == 0) &&
        (check.low || check.high)) {
      return at;
    }
  }
  return std::nullopt;
}

// Makes a changed desktopfs block pass for one the volume wrote, as whoever prepares a volume to
// attack with would: a block that keeps its own check gets it again, and any other has its check
// replaced wherever a pointer holds the one it had, and so on up to a checkpoint.
void recheck(Bytes &image, const Seed &seed, uint64_t block, const Bytes &before, int depth) {
  constexpr auto kSize = desktopfs::kBlockSize;
  auto *now = image.data() + block * kSize;
  if (auto own = ownCheck(before.data())) {
    memset(now + *own, 0, 16);
    auto check = desktopfs::check(now);
    memcpy(now + *own, &check.low, 8);
    memcpy(now + *own + 8, &check.high, 8);
    return;
  }
  auto old = desktopfs::check(before.data());
  auto next = desktopfs::check(now);
  if ((old == next) || (depth > 12)) {
    return;
  }
  uint8_t sought[16], put[16];
  memcpy(sought, &old.low, 8);
  memcpy(sought + 8, &old.high, 8);
  memcpy(put, &next.low, 8);
  memcpy(put + 8, &next.high, 8);
  for (auto holder : seed.structure) {
    auto *at = image.data() + holder * kSize;
    Bytes was;
    for (size_t offset = 0; offset + 16 <= kSize; offset += 8) {
      if (memcmp(at + offset, sought, 16) == 0) {
        if (was.empty()) {
          was.assign(at, at + kSize);
        }
        memcpy(at + offset, put, 16);
      }
    }
    if (!was.empty()) {
      recheck(image, seed, holder, was, depth + 1);
    }
  }
}

// The seed's bytes with a few blocks changed, the same for a seed and a case every time.
Bytes mutated(const Seed &seed, bool desktopfs, std::mt19937_64 &random) {
  auto image = seed.image;
  auto size = seed.blockSize;
  // Most cases keep a desktopfs volume's checks true, since one that fails only shows the check
  // works; some leave them, for what a failed check does.
  auto rechecking = desktopfs && (random() % 5 != 0);
  auto changes = 1 + random() % 4;
  for (uint64_t change = 0; change < changes; ++change) {
    auto structural = seed.data.empty() || (random() % 10 != 0);
    const auto &from = structural ? seed.structure : seed.data;
    auto block = from[random() % from.size()];
    Bytes before(image.begin() + static_cast<ptrdiff_t>(block * size),
                 image.begin() + static_cast<ptrdiff_t>((block + 1) * size));
    auto after = before;
    mutateBlock(after.data(), size, seed, random);

    // A block's copies change with it, or the format reads the copy and repairs the block; now and
    // then only the one does, which is that case.
    std::vector<uint64_t> targets{block};
    if (auto twins = seed.twins.find(block); (twins != seed.twins.end()) && (random() % 4 != 0)) {
      targets = twins->second;
    }
    for (auto target : targets) {
      Bytes was(image.begin() + static_cast<ptrdiff_t>(target * size),
                image.begin() + static_cast<ptrdiff_t>((target + 1) * size));
      memcpy(image.data() + target * size, after.data(), size);
      if (rechecking) {
        recheck(image, seed, target, was, 0);
      }
    }
  }
  return image;
}

// Everything one case does with a changed volume.
template <typename Kind> Outcome exercise(const Seed &seed, Bytes image, std::mt19937_64 &random) {
  auto repaired = image;
  MemoryDevice device(seed.blockSize, std::move(image));
  auto outcome = kRefused;
  {
    Mounted<Kind> mounted(device);
    if (mounted.mount()) {
      outcome = kExercised;
      Budget budget;
      auto listed = walk(mounted, mounted.format.root(), 0, budget);
      Space space;
      (void)finish(mounted.executor, mounted.format.space(mounted.reader, space));
      if (!mounted.format.readOnly()) {
        change(mounted, listed, random);
        Budget again;
        walk(mounted, mounted.format.root(), 0, again);
      }
      ScrubReport report;
      (void)finish(mounted.executor, mounted.format.scrub(mounted.reader, true, true, report));
    }
  }

  // Repair is asked of a volume nothing has mounted, as it was before any of the above, and what
  // it leaves is mounted and read.
  MemoryDevice other(seed.blockSize, std::move(repaired));
  ScrubReport report;
  bool mended = false;
  {
    Mounted<Kind> mounted(other);
    mended = finish(mounted.executor, mounted.reader.describe()) &&
             finish(mounted.executor, mounted.format.repair(mounted.reader, true, report));
  }
  if (mended) {
    Mounted<Kind> mounted(other);
    if (mounted.mount()) {
      Budget budget;
      walk(mounted, mounted.format.root(), 0, budget);
    }
  }
  return outcome;
}

struct Options {
  std::string format = "both";
  uint64_t seed = 1;
  uint64_t cases = 2000;
  std::optional<uint64_t> only;
  unsigned jobs = 0;
  unsigned seconds = 20;
  std::string keep;
  bool verbose = false;
};

int runCase(const Seed &seed, bool desktopfs, const Options &options, uint64_t number) {
  std::mt19937_64 random(options.seed * 0x9e3779b97f4a7c15ull + number);
  auto image = mutated(seed, desktopfs, random);
  if (!options.keep.empty()) {
    auto path = options.keep + "/" + (desktopfs ? "desktopfs-" : "fat-") +
                std::to_string(options.seed) + "-" + std::to_string(number) + ".img";
    if (auto *file = fopen(path.c_str(), "wb")) {
      fwrite(image.data(), 1, image.size(), file);
      fclose(file);
      fprintf(stderr, "The volume is %s.\n", path.c_str());
    }
  }
  try {
    return desktopfs ? exercise<DesktopFormat>(seed, std::move(image), random)
                     : exercise<FatFormat>(seed, std::move(image), random);
  } catch (const Stuck &) {
    return kStuck;
  }
}

// Runs every case of one format, each in a process of its own, `jobs` at a time, and gives back
// how many failed.
uint64_t run(const Seed &seed, bool desktopfs, const Options &options) {
  const char *name = desktopfs ? "desktopfs" : "fat";
  if (options.only) {
    auto outcome = runCase(seed, desktopfs, options, *options.only);
    printf("%s case %llu: %s\n", name, static_cast<unsigned long long>(*options.only),
           outcome == kExercised ? "mounted"
           : outcome == kRefused ? "refused"
                                 : "STUCK");
    return outcome == kStuck;
  }

  std::map<pid_t, uint64_t> running;
  uint64_t mountedCount = 0, refused = 0, failed = 0;
  auto reap = [&] {
    int status = 0;
    auto child = wait(&status);
    auto found = running.find(child);
    if (found == running.end()) {
      return;
    }
    auto number = found->second;
    running.erase(found);
    if (WIFEXITED(status) && (WEXITSTATUS(status) == kExercised)) {
      ++mountedCount;
    } else if (WIFEXITED(status) && (WEXITSTATUS(status) == kRefused)) {
      ++refused;
    } else {
      ++failed;
      char how[64];
      if (WIFSIGNALED(status)) {
        snprintf(how, sizeof(how),
                 WTERMSIG(status) == SIGALRM ? "did not finish in %u s" : "signal %d",
                 WTERMSIG(status) == SIGALRM ? options.seconds
                                             : static_cast<unsigned>(WTERMSIG(status)));
      } else if (WEXITSTATUS(status) == kStuck) {
        snprintf(how, sizeof(how), "an operation never finished");
      } else {
        snprintf(how, sizeof(how), "exit %d", WEXITSTATUS(status));
      }
      printf("FAILED %s: %s. Again with --format %s --seed %llu --case %llu\n", name, how, name,
             static_cast<unsigned long long>(options.seed),
             static_cast<unsigned long long>(number));
      fflush(stdout);
    }
  };
  for (uint64_t number = 0; number < options.cases; ++number) {
    while (running.size() >= options.jobs) {
      reap();
    }
    fflush(stdout);
    auto child = fork();
    if (child < 0) {
      perror("fork");
      exit(1);
    }
    if (child == 0) {
      alarm(options.seconds);
      _exit(runCase(seed, desktopfs, options, number));
    }
    running[child] = number;
  }
  while (!running.empty()) {
    reap();
  }
  printf("%s: %llu cases from seed %llu: %llu mounted, %llu refused, %llu failed.\n", name,
         static_cast<unsigned long long>(options.cases),
         static_cast<unsigned long long>(options.seed),
         static_cast<unsigned long long>(mountedCount), static_cast<unsigned long long>(refused),
         static_cast<unsigned long long>(failed));
  return failed;
}

void quiet(const char *, const char *, void *) {}

int usage() {
  fprintf(stderr, "usage: volume-mutations [--format fat|desktopfs|both] [--seed N] [--cases N]\n"
                  "                        [--case N] [--jobs N] [--seconds N] [--keep DIRECTORY]\n"
                  "                        [--verbose]\n"
                  "  --format    the format whose volumes are changed (both)\n"
                  "  --seed      what every case's changes are drawn from (1)\n"
                  "  --cases     how many changed volumes to try (2000)\n"
                  "  --case      run one case in this process, to debug it\n"
                  "  --jobs      cases run at once (one per processor)\n"
                  "  --seconds   how long a case may take (20)\n"
                  "  --keep      write each changed volume here before it is tried\n"
                  "  --verbose   print what the format logs\n");
  return 2;
}
} // namespace

int mutations(int argc, char **argv) {
  Options options;
  for (int index = 1; index < argc; ++index) {
    std::string argument = argv[index];
    auto value = [&]() -> const char * { return (index + 1 < argc) ? argv[++index] : nullptr; };
    const char *given = nullptr;
    if (argument == "--verbose") {
      options.verbose = true;
    } else if (!(given = value())) {
      return usage();
    } else if (argument == "--format") {
      options.format = given;
    } else if (argument == "--seed") {
      options.seed = strtoull(given, nullptr, 0);
    } else if (argument == "--cases") {
      options.cases = strtoull(given, nullptr, 0);
    } else if (argument == "--case") {
      options.only = strtoull(given, nullptr, 0);
    } else if (argument == "--jobs") {
      options.jobs = static_cast<unsigned>(strtoul(given, nullptr, 0));
    } else if (argument == "--seconds") {
      options.seconds = static_cast<unsigned>(strtoul(given, nullptr, 0));
    } else if (argument == "--keep") {
      options.keep = given;
    } else {
      return usage();
    }
  }
  if ((options.format != "fat") && (options.format != "desktopfs") && (options.format != "both")) {
    return usage();
  }
  if (!options.jobs) {
    auto processors = sysconf(_SC_NPROCESSORS_ONLN);
    options.jobs = processors > 0 ? static_cast<unsigned>(processors) : 1;
  }
  if (!options.verbose) {
    base::setHostLogSink(quiet, nullptr);
  }

  uint64_t failed = 0;
  if (options.format != "desktopfs") {
    failed += run(fatSeed(), false, options);
  }
  if (options.format != "fat") {
    failed += run(desktopfsSeed(), true, options);
  }
  return failed ? 1 : 0;
}
} // namespace desktop::filesystem

// What the address sanitizer does when the harness is built with it: an allocation a changed field
// asks for that no volume this small needs is a failure rather than a slow success.
extern "C" const char *__asan_default_options() {
  return "detect_leaks=0:max_allocation_size_mb=1024";
}

int main(int argc, char **argv) { return desktop::filesystem::mutations(argc, argv); }
