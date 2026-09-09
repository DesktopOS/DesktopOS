/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Loaded objects at run time
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/module.h>
#include <base/objects.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <dlfcn.h>
#include <elf.h>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <memory>
#include <mutex>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <utility>
#include <vector>

// What dlopen and its friends are made of. See user-include/base/objects.h for the split between
// this and the Loader.
//
// Here rather than in libbase for the reason library/base-cpp/stats.cpp is here: reaching the
// Loader means a channel, an executor and Cap'n Proto, none of which libbase has. The C library's
// own entry points are the __dlapi_ hooks in library/base/mlibc/dynamic.cpp, which are in the
// program rather than in a library and do nothing but call these.
namespace desktop::base {
namespace {

// One object, as this process needs to see it.
//
// Everything down to `global` comes from whoever said the object existed -- the Loader's module
// table at start-up, or its reply to an open afterwards. The rest is read out of the object's own
// dynamic section on first use, because most objects are never asked for a symbol and parsing one
// that is never asked is work nothing wanted.
struct Entry {
  std::string name;
  uintptr_t base = 0;
  const Elf64_Phdr *phdrs = nullptr;
  size_t phdrCount = 0;
  uint64_t tlsIndex = 0;

  // Which load this object arrived in, matching the Loader's own grouping: zero for everything the
  // process started with, and one per open that placed something. Only two things read it -- which
  // objects a global lookup may reach, and which of them a handle's own lookup may.
  size_t group = 0;

  // Whether a lookup that named no object may find names here. Everything the process started with
  // is; an object opened RTLD_LOCAL is not.
  bool global = true;

  bool read = false;
  const Elf64_Sym *symbols = nullptr;
  const char *strings = nullptr;
  const uint32_t *hash = nullptr;
  std::vector<std::string> needed;
};

// Everything above, and the one lock over it.
//
// Recursive because an exception can be thrown while this is held: opening an object talks to the
// Loader, and unwinding out of that walks the objects to find the frame descriptions. A plain mutex
// would deadlock the throw against the open that caused it.
std::recursive_mutex &registryLock() {
  static std::recursive_mutex lock;
  return lock;
}

// Held by pointer rather than by value because the pointer is the handle: dlopen answers with one
// of these and the caller keeps it, so a vector that moved its elements as it grew would hand out
// handles that a later open invalidated.
using Registry = std::vector<std::unique_ptr<Entry>>;

Registry &entries() {
  static Registry loaded;
  return loaded;
}

// Where the Loader's table is, written before the first thread has a control block and read on
// first use. Not guarded, because the write happens before anything else in the process runs.
const Modules *Initial = nullptr;
bool Seeded = false;

// What dlopen(nullptr) answers with. Its address is the whole of it: a handle has to be something
// that is not null and is not any object, and this is both.
char GlobalScope = 0;

// What the last failure was, per thread, and whether it is still owed to somebody. dlerror answers
// once and then answers nothing, which is what the second is for.
thread_local char Error[192];
thread_local bool Pending = false;

void fail(const char *format, ...) __attribute__((format(printf, 1, 2)));

void fail(const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  vsnprintf(Error, sizeof(Error), format, arguments);
  va_end(arguments);
  Pending = true;
}

// Whether a link-time address falls inside one of the object's loadable segments. What it is for is
// reading the dynamic section: an entry there is a link-time address on this system and a runtime
// one on some others, and this is how the two are told apart.
bool covers(const Entry &entry, uintptr_t address) {
  for (size_t i = 0; i < entry.phdrCount; ++i) {
    const auto &phdr = entry.phdrs[i];
    if ((phdr.p_type == PT_LOAD) && (address >= phdr.p_vaddr) &&
        (address - phdr.p_vaddr < phdr.p_memsz)) {
      return true;
    }
  }

  return false;
}

// One dynamic entry's value, as an address in this process, or zero for one that is neither.
const void *at(const Entry &entry, uintptr_t value) {
  if (covers(entry, value)) {
    return reinterpret_cast<const void *>(entry.base + value);
  }

  // Already biased, which is what a linker that relocated its own dynamic section leaves. Checked
  // rather than assumed either way, because getting it wrong reads a symbol table twice as far into
  // memory as it should and answers with rubbish.
  if ((value >= entry.base) && covers(entry, value - entry.base)) {
    return reinterpret_cast<const void *>(value);
  }

  return nullptr;
}

// Reads the tables a lookup needs out of the object itself. Leaves them null for an object whose
// dynamic section says nothing useful, which is then simply an object no name is found in.
void readDynamic(Entry &entry) {
  if (entry.read) {
    return;
  }

  entry.read = true;

  const Elf64_Dyn *dynamic = nullptr;
  for (size_t i = 0; i < entry.phdrCount; ++i) {
    if (entry.phdrs[i].p_type == PT_DYNAMIC) {
      dynamic = reinterpret_cast<const Elf64_Dyn *>(entry.base + entry.phdrs[i].p_vaddr);
      break;
    }
  }

  if (!dynamic) {
    return;
  }

  // Two passes, because DT_NEEDED is an offset into the string table and the tag saying where that
  // is may come after it.
  for (auto cursor = dynamic; cursor->d_tag != DT_NULL; ++cursor) {
    switch (cursor->d_tag) {
    case DT_STRTAB:
      entry.strings = static_cast<const char *>(at(entry, cursor->d_un.d_ptr));
      break;

    case DT_SYMTAB:
      entry.symbols = static_cast<const Elf64_Sym *>(at(entry, cursor->d_un.d_ptr));
      break;

    case DT_GNU_HASH:
      entry.hash = static_cast<const uint32_t *>(at(entry, cursor->d_un.d_ptr));
      break;

    default:
      break;
    }
  }

  if (!entry.strings) {
    return;
  }

  for (auto cursor = dynamic; cursor->d_tag != DT_NULL; ++cursor) {
    if (cursor->d_tag == DT_NEEDED) {
      entry.needed.emplace_back(entry.strings + cursor->d_un.d_val);
    }
  }
}

uint32_t hashName(const char *name) {
  uint32_t hash = 5381;
  for (auto cursor = name; *cursor; ++cursor) {
    hash = (hash << 5) + hash + static_cast<uint8_t>(*cursor);
  }

  return hash;
}

// Finds a name in one object, or null. The same walk services/loader/dynamic.cpp does, over the
// same table, read here through the process's own mapping of it.
const Elf64_Sym *lookupIn(const Entry &entry, const char *name, uint32_t hash) {
  if (!entry.hash || !entry.symbols || !entry.strings) {
    return nullptr;
  }

  auto buckets = entry.hash[0];
  auto firstSymbol = entry.hash[1];
  auto filterWords = entry.hash[2];
  auto filterShift = entry.hash[3];

  if (!buckets) {
    return nullptr;
  }

  auto filter = reinterpret_cast<const uint64_t *>(entry.hash + 4);
  auto word = filter[(hash / 64) % filterWords];
  auto mask = (uint64_t{1} << (hash % 64)) | (uint64_t{1} << ((hash >> filterShift) % 64));
  if ((word & mask) != mask) {
    return nullptr;
  }

  auto bucket = reinterpret_cast<const uint32_t *>(filter + filterWords);
  auto chain = bucket + buckets;

  auto index = bucket[hash % buckets];
  if (index < firstSymbol) {
    return nullptr;
  }

  for (;;) {
    auto value = chain[index - firstSymbol];
    if ((value | 1) == (hash | 1)) {
      const auto &symbol = entry.symbols[index];
      if (!strcmp(entry.strings + symbol.st_name, name)) {
        return &symbol;
      }
    }

    if (value & 1) {
      return nullptr;
    }

    ++index;
  }
}

// How many entries the object's symbol table has.
//
// A GNU hash table does not say, so it is worked out: the highest bucket names a chain, and the
// chain runs to its end marker. Only dladdr needs this -- a lookup by name reaches the table
// through the hash and never has to know how long it is.
size_t symbolCount(const Entry &entry) {
  auto buckets = entry.hash[0];
  auto firstSymbol = entry.hash[1];
  auto filterWords = entry.hash[2];

  if (!buckets) {
    return firstSymbol;
  }

  auto bucket = reinterpret_cast<const uint32_t *>(
      reinterpret_cast<const uint64_t *>(entry.hash + 4) + filterWords);
  auto chain = bucket + buckets;

  uint32_t last = 0;
  for (uint32_t i = 0; i < buckets; ++i) {
    last = bucket[i] > last ? bucket[i] : last;
  }

  if (last < firstSymbol) {
    return firstSymbol;
  }

  while (!(chain[last - firstSymbol] & 1)) {
    ++last;
  }

  return last + 1;
}

// The objects a lookup that named none of them may reach, in the order it asks them.
//
// The same order the Loader binds against, and for the same reasons: the executable first, then
// what it was built against, then whatever was opened afterwards in the order it was opened. Each
// group is walked backwards because a group is held with its dependencies first.
std::vector<Entry *> globalScope() {
  std::vector<Entry *> scope;
  auto &loaded = entries();
  scope.reserve(loaded.size());

  size_t groups = 0;
  for (const auto &entry : loaded) {
    groups = entry->group > groups ? entry->group : groups;
  }

  for (size_t group = 0; group <= groups; ++group) {
    for (auto i = loaded.size(); i-- > 0;) {
      if ((loaded[i]->group == group) && loaded[i]->global) {
        scope.push_back(loaded[i].get());
      }
    }
  }

  return scope;
}

// And the objects one handle stands for: the object itself and everything it needs, breadth first,
// which is the order dlsym searches.
std::vector<Entry *> scopeOf(Entry &root) {
  std::vector<Entry *> scope{&root};

  for (size_t i = 0; i < scope.size(); ++i) {
    readDynamic(*scope[i]);

    // By value, because the loop below appends to `scope` and can move what a reference named.
    auto needed = scope[i]->needed;

    for (const auto &name : needed) {
      for (auto &candidate : entries()) {
        if (candidate->name != name) {
          continue;
        }

        auto known = false;
        for (const auto *held : scope) {
          if (held == candidate.get()) {
            known = true;
            break;
          }
        }

        if (!known) {
          scope.push_back(candidate.get());
        }

        break;
      }
    }
  }

  return scope;
}

// Which object an address is in, or null.
Entry *objectAt(uintptr_t address) {
  for (auto &entry : entries()) {
    for (size_t i = 0; i < entry->phdrCount; ++i) {
      const auto &phdr = entry->phdrs[i];
      if ((phdr.p_type == PT_LOAD) && (address >= entry->base + phdr.p_vaddr) &&
          (address - entry->base - phdr.p_vaddr < phdr.p_memsz)) {
        return entry.get();
      }
    }
  }

  return nullptr;
}

// The Loader's table, turned into records of our own. Done on first use rather than when the table
// is recorded, because that happens before the first thread has a control block and so before
// anything may allocate.
void seed() {
  if (Seeded) {
    return;
  }

  Seeded = true;
  if (!Initial) {
    return;
  }

  auto &loaded = entries();
  loaded.reserve(Initial->count);

  for (uint64_t i = 0; i < Initial->count; ++i) {
    const auto &module = Initial->modules[i];

    auto entry = std::make_unique<Entry>();
    entry->name = reinterpret_cast<const char *>(module.name);
    entry->base = module.base;
    entry->phdrs = reinterpret_cast<const Elf64_Phdr *>(module.phdrs);
    entry->phdrCount = module.phdrCount;
    entry->tlsIndex = module.tlsIndex;
    loaded.push_back(std::move(entry));
  }
}

Entry *byBase(uintptr_t base) {
  for (auto &entry : entries()) {
    if (entry->base == base) {
      return entry.get();
    }
  }

  return nullptr;
}

Entry *byName(const char *name) {
  for (auto &entry : entries()) {
    if (entry->name == name) {
      return entry.get();
    }
  }

  return nullptr;
}

// What the Loader placed, if anything, for one open.
struct Placed {
  uintptr_t base = 0;
  std::vector<std::unique_ptr<Entry>> objects;

  // What has to run before the object is used, in the order the Loader gave them: a dependency
  // before whatever needed it. Run by the caller because the Loader cannot call into this process.
  std::vector<std::pair<uintptr_t, uint64_t>> initialisers;
};

// A channel to the Loader, opened through the service registry every process is created holding.
//
// Opened per call rather than kept, because these calls are rare and a channel held open is a
// channel the Loader has to keep a connection for. What it costs is one extra round trip on a
// dlopen, against a connection per process that has ever called one.
Async<ChannelHandle> reachLoader(Executor &executor, SystemCallError &status) {
  auto bootstrap = bootstrapChannel();
  if (!bootstrap.isValid()) {
    status = SystemCallError::kNoCall;
    co_return ChannelHandle();
  }

  rpc::Client transport(executor, bootstrap, ::desktop::rpc::ServiceRegistry::kInterfaceId);
  ::desktop::rpc::ServiceRegistry::Client registry(transport);
  transport.start();

  auto request = registry.openRequest();
  request.setName("loader");

  auto opened = co_await request.send();
  transport.stop();

  if (!opened.ok()) {
    status = opened.status();
    co_return ChannelHandle();
  }

  co_return opened.handles.service;
}

Task askLoader(Executor &executor, const char *name, bool global, Placed &placed,
               SystemCallError &status) {
  auto reached = co_await reachLoader(executor, status);
  if (!reached.isValid()) {
    executor.stop();
    co_return;
  }

  Channel channel(reached);
  rpc::Client transport(executor, channel.handle(), ::desktop::rpc::Loader::kInterfaceId);
  ::desktop::rpc::Loader::Client loader(transport);
  transport.start();

  auto request = loader.openObjectRequest();
  request.setName(name);
  request.setGlobal(global);

  auto answer = co_await request.send();
  transport.stop();

  if (!answer.ok()) {
    status = answer.status();
    executor.stop();
    co_return;
  }

  placed.base = answer.results().getBase();
  for (auto object : answer.results().getObjects()) {
    auto entry = std::make_unique<Entry>();
    entry->name = object.getName().cStr();
    entry->base = object.getBase();
    entry->phdrs = reinterpret_cast<const Elf64_Phdr *>(object.getPhdrs());
    entry->phdrCount = object.getPhdrCount();
    entry->global = global;
    placed.objects.push_back(std::move(entry));
    placed.initialisers.emplace_back(object.getInitArray(), object.getInitCount());
  }

  status = SystemCallError::kSuccess;
  executor.stop();
}

Task tellLoader(Executor &executor, uintptr_t base, SystemCallError &status) {
  auto reached = co_await reachLoader(executor, status);
  if (!reached.isValid()) {
    executor.stop();
    co_return;
  }

  Channel channel(reached);
  rpc::Client transport(executor, channel.handle(), ::desktop::rpc::Loader::kInterfaceId);
  ::desktop::rpc::Loader::Client loader(transport);
  transport.start();

  auto request = loader.closeObjectRequest();
  request.setBase(base);

  auto answer = co_await request.send();
  transport.stop();

  status = answer.ok() ? SystemCallError::kSuccess : answer.status();
  executor.stop();
}

// What went wrong, in the words dlerror should say rather than a number.
const char *describe(SystemCallError status) {
  switch (status) {
  case SystemCallError::kNotFound:
    return "no library directory holds it";
  case SystemCallError::kBadFormat:
    return "it names something nothing defines";
  case SystemCallError::kNoCall:
    return "it needs thread-local storage of its own, which cannot be added after start-up";
  case SystemCallError::kNoMemory:
    return "there is no memory for it";
  default:
    return "the loader would not place it";
  }
}
} // namespace

void recordObjects(const Modules *modules) { Initial = modules; }

uint64_t objectsLoaded() {
  std::lock_guard held(registryLock());
  seed();
  return entries().size();
}

int iterateObjects(int (*callback)(const LoadedObject &object, void *data), void *data) {
  std::lock_guard held(registryLock());
  seed();

  for (const auto &entry : entries()) {
    LoadedObject object{
        .name = entry->name.c_str(),
        .base = entry->base,
        .phdrs = entry->phdrs,
        .phdrCount = entry->phdrCount,
        .tlsIndex = entry->tlsIndex,
    };

    if (auto result = callback(object, data)) {
      return result;
    }
  }

  return 0;
}

void *openObject(const char *name, int flags) {
  std::lock_guard held(registryLock());
  seed();

  // dlopen(nullptr) is a handle on the global scope rather than on any object.
  if (!name) {
    return &GlobalScope;
  }

  // RTLD_NOLOAD asks only whether it is already there. The call still goes to the Loader when it
  // is, so that the reference it takes is one a close can give back; what the test above stops is
  // the Loader placing anything.
  if ((flags & RTLD_NOLOAD) && !byName(name)) {
    fail("%s is not already loaded", name);
    return nullptr;
  }

  Executor executor;
  if (!executor.valid()) {
    fail("%s could not be opened: there is no port to ask the loader on", name);
    return nullptr;
  }

  Placed placed;
  auto status = SystemCallError::kUnexpected;
  executor.spawn(askLoader(executor, name, (flags & RTLD_GLOBAL) != 0, placed, status));
  executor.run();

  if (status != SystemCallError::kSuccess) {
    fail("%s could not be opened: %s", name, describe(status));
    return nullptr;
  }

  // One group per open, matching what the Loader gave the same objects. Empty when the name was
  // already loaded, which leaves the group it already had.
  if (!placed.objects.empty()) {
    auto &loaded = entries();

    size_t group = 0;
    for (const auto &entry : loaded) {
      group = entry->group > group ? entry->group : group;
    }

    ++group;

    loaded.reserve(loaded.size() + placed.objects.size());
    for (auto &entry : placed.objects) {
      entry->group = group;
      loaded.push_back(std::move(entry));
    }

    // And only now, because a constructor may call dlsym or throw, and either walks what was just
    // added. Dependencies first, which is the order they arrived in.
    for (const auto &[array, count] : placed.initialisers) {
      auto functions = reinterpret_cast<void (**)()>(array);
      for (uint64_t i = 0; array && (i < count); ++i) {
        functions[i]();
      }
    }
  }

  auto *root = byBase(placed.base);
  if (!root) {
    fail("%s was opened at an address this process does not know", name);
    return nullptr;
  }

  // An object already loaded and now asked for globally joins the scope a lookup that names no
  // object searches, along with everything that came in with it. The Loader does the same to its
  // own copy of the graph, so that what a later open binds against and what a later dlsym finds
  // stay the same set.
  if (flags & RTLD_GLOBAL) {
    for (auto &entry : entries()) {
      entry->global = entry->global || (entry->group == root->group);
    }
  }

  return root;
}

void *resolveSymbol(void *handle, const char *name, const void *caller, const char *version) {
  std::lock_guard held(registryLock());
  seed();

  if (version) {
    fail("%s was asked for at version %s, and nothing here builds a versioned object", name,
         version);
    return nullptr;
  }

  std::vector<Entry *> scope;

  if (handle == RTLD_NEXT) {
    // Everything after the object the call came from, in the global order. What it is for is a
    // wrapper calling the function it wraps.
    auto *from = objectAt(reinterpret_cast<uintptr_t>(caller));
    if (!from) {
      fail("RTLD_NEXT was used from an address in no loaded object");
      return nullptr;
    }

    auto global = globalScope();
    auto after = false;
    for (auto *entry : global) {
      if (after) {
        scope.push_back(entry);
      }

      after = after || (entry == from);
    }
  } else if (!handle || (handle == &GlobalScope)) {
    scope = globalScope();
  } else {
    auto *root = static_cast<Entry *>(handle);

    auto known = false;
    for (const auto &entry : entries()) {
      known = known || (entry.get() == root);
    }

    if (!known) {
      fail("%s was asked for through a handle this process did not hand out", name);
      return nullptr;
    }

    scope = scopeOf(*root);
  }

  auto hash = hashName(name);
  for (auto *entry : scope) {
    readDynamic(*entry);

    auto symbol = lookupIn(*entry, name, hash);
    if (symbol && (symbol->st_shndx != SHN_UNDEF)) {
      return reinterpret_cast<void *>(entry->base + symbol->st_value);
    }
  }

  fail("%s is defined by no object in scope", name);
  return nullptr;
}

int describeAddress(const void *address, ObjectSymbol &into) {
  std::lock_guard held(registryLock());
  seed();

  auto wanted = reinterpret_cast<uintptr_t>(address);
  auto *entry = objectAt(wanted);
  if (!entry) {
    return -1;
  }

  into.file = entry->name.c_str();
  into.base = reinterpret_cast<void *>(entry->base);
  into.symbol = nullptr;
  into.address = nullptr;

  readDynamic(*entry);
  if (!entry->symbols || !entry->strings || !entry->hash) {
    return 0;
  }

  // The defined symbol that begins nearest below the address, and covers it where it says how far
  // it reaches. A symbol of no size says nothing about where it ends, so the nearest one below is
  // the whole of what can be claimed about it.
  const Elf64_Sym *best = nullptr;
  auto count = symbolCount(*entry);
  for (size_t i = 0; i < count; ++i) {
    const auto &symbol = entry->symbols[i];
    if ((symbol.st_shndx == SHN_UNDEF) || !symbol.st_value) {
      continue;
    }

    auto at = entry->base + symbol.st_value;
    if ((at > wanted) || (symbol.st_size && (wanted - at >= symbol.st_size))) {
      continue;
    }

    if (!best || (symbol.st_value > best->st_value)) {
      best = &symbol;
    }
  }

  if (best) {
    into.symbol = entry->strings + best->st_name;
    into.address = reinterpret_cast<void *>(entry->base + best->st_value);
  }

  return 0;
}

int closeObject(void *handle) {
  std::lock_guard held(registryLock());
  seed();

  if (handle == &GlobalScope) {
    return 0;
  }

  auto *root = static_cast<const Entry *>(handle);
  auto known = false;
  for (const auto &entry : entries()) {
    known = known || (entry.get() == root);
  }

  if (!known) {
    fail("a handle this process did not hand out was closed");
    return -1;
  }

  Executor executor;
  if (!executor.valid()) {
    fail("%s could not be closed: there is no port to tell the loader on", root->name.c_str());
    return -1;
  }

  auto status = SystemCallError::kUnexpected;
  executor.spawn(tellLoader(executor, root->base, status));
  executor.run();

  if (status != SystemCallError::kSuccess) {
    fail("%s could not be closed: %ld", root->name.c_str(), static_cast<long>(status));
    return -1;
  }

  return 0;
}

const char *objectError() {
  if (!Pending) {
    return nullptr;
  }

  Pending = false;
  return Error;
}
} // namespace desktop::base
