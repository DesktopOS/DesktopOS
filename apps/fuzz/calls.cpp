/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The system call fuzzer
 *   Desktop Fuzzer
 **********************************************************/
#include "calls.h"

#include <atomic>
#include <base/clock.h>
#include <base/log.h>
#include <base/system/description.h>
#include <iterator>
#include <mutex>
#include <random>
#include <stdlib.h>
#include <string.h>
#include <string_view>
#include <sys/mman.h>
#include <thread>
#include <type_traits>
#include <vector>

// Random system calls, typed by their declarations, from a process expected to die: every argument
// drawn as its type suggests, from handles of every kind this process makes and is given, at full
// rights and fewer, closed and reserved; pointers into memory that is there, read-only, absent,
// the kernel's and across the end of a mapping; lengths and deadlines at their edges. Calls that
// would only end or wedge this process, or act on the whole machine, are left out. A call answered
// kUnexpected is the kernel failing to map an exception to an error, and a number that names no
// call answered anything but kNoCall a dispatch fault: either is logged, and the process exits 3 at
// once. See fuzzing.md#system-calls.
namespace desktop::fuzz {
namespace {

constexpr uint64_t kUserLimit = 0x0000800000000000;
constexpr size_t kPage = 4096;
constexpr size_t kBuffer = 64 * 1024;
constexpr size_t kMaximumPool = 256;

enum class Kind : uint8_t {
  kHandle,
  kRights,
  kPointer,
  kBuffer,
  kText,
  kEnum,
  kBool,
  kDeadline,
  kInteger
};

struct Argument {
  Kind kind = Kind::kInteger;
  ObjectType object = ObjectType::kNone;
  uint32_t size = 0;
  bool written = false;
  const char *name = nullptr;
};

template <typename T> struct TagOf {
  using Type = void;
};
template <typename Tag> struct TagOf<TypedHandle<Tag>> {
  using Type = Tag;
};

template <typename T> constexpr ObjectType objectOf() {
  using Tag = typename TagOf<T>::Type;
  if constexpr (std::is_void_v<Tag>) {
    return ObjectType::kNone;
  } else {
    return ObjectTypeOf<Tag>::kValue;
  }
}

constexpr bool deadline(std::string_view name) {
  return name.find("deadline") != std::string_view::npos;
}

// What an argument is, from its declared type alone.
template <typename T> constexpr Argument describe(const char *name) {
  if constexpr (std::is_base_of_v<Handle, T>) {
    return {Kind::kHandle, objectOf<T>(), sizeof(T), false, name};
  } else if constexpr (std::is_same_v<T, HandleRights>) {
    return {Kind::kRights, ObjectType::kNone, sizeof(T), false, name};
  } else if constexpr (std::is_pointer_v<T>) {
    using Pointee = std::remove_pointer_t<T>;
    using Bare = std::remove_cv_t<Pointee>;
    constexpr auto written = !std::is_const_v<Pointee>;
    if constexpr (std::is_void_v<Bare>) {
      return {Kind::kBuffer, ObjectType::kNone, 0, written, name};
    } else if constexpr (std::is_same_v<Bare, char>) {
      return {Kind::kText, ObjectType::kNone, 1, written, name};
    } else {
      return {Kind::kPointer, objectOf<Bare>(), sizeof(Bare), written, name};
    }
  } else if constexpr (std::is_enum_v<T>) {
    return {Kind::kEnum, ObjectType::kNone, sizeof(T), false, name};
  } else if constexpr (std::is_same_v<T, bool>) {
    return {Kind::kBool, ObjectType::kNone, 1, false, name};
  } else {
    return {deadline(name) ? Kind::kDeadline : Kind::kInteger, ObjectType::kNone, sizeof(T), false,
            name};
  }
}

struct Call {
  const char *name;
  long number;
  bool noReturn;
  Argument arguments[6];
};

#define DESKTOP_FUZZ_ARGUMENT(type, name) describe<type>(#name),
#define DESKTOP_FUZZ_CALL(name, number, noReturn, arguments)                                       \
  Call{#name, number, noReturn, {arguments}},
const Call kCalls[] = {DESKTOP_SYSTEM_CALLS(DESKTOP_FUZZ_CALL, DESKTOP_FUZZ_ARGUMENT)};
#undef DESKTOP_FUZZ_CALL
#undef DESKTOP_FUZZ_ARGUMENT

// Calls left out: those that only end, wedge or corrupt this process, which a child would do in its
// first few calls, and those that reach the whole machine, or print to the console a run is judged
// by.
constexpr std::string_view kLeftOut[] = {
    "processExit",      "threadExit",       "debugHang",           "systemSimulateShortage",
    "traceControl",     "traceFlushKernel", "debugConsoleRelease", "debugWrite",
    "threadSetPointer", "threadContinue",   "threadWriteState",    "processWriteMemory",
    "processSetLimit",  "exceptionRaise",
};

bool leftOut(const Call &call) {
  for (auto name : kLeftOut) {
    if (name == call.name) {
      return true;
    }
  }
  return false;
}

long trap(long number, const long (&values)[6]) {
#if defined(__aarch64__)
  register long result __asm__("x0") = values[0];
  register long second __asm__("x1") = values[1];
  register long third __asm__("x2") = values[2];
  register long fourth __asm__("x3") = values[3];
  register long fifth __asm__("x4") = values[4];
  register long sixth __asm__("x5") = values[5];
  register long call __asm__("x8") = number;
  __asm__ __volatile__("svc #0"
                       : "+r"(result)
                       : "r"(second), "r"(third), "r"(fourth), "r"(fifth), "r"(sixth), "r"(call)
                       : "memory", "cc");
  return result;
#elif defined(__x86_64__)
  long result;
  register long fourth __asm__("r10") = values[3];
  register long fifth __asm__("r8") = values[4];
  register long sixth __asm__("r9") = values[5];
  __asm__ __volatile__("syscall"
                       : "=a"(result)
                       : "a"(number), "D"(values[0]), "S"(values[1]), "d"(values[2]), "r"(fourth),
                         "r"(fifth), "r"(sixth)
                       : "rcx", "r11", "memory", "cc");
  return result;
#else
#error "No system call trap for this architecture."
#endif
}

uint64_t monotonic() {
  return static_cast<uint64_t>(base::MonotonicClock::now().time_since_epoch().count());
}

uint64_t mix(uint64_t seed, uint64_t index) {
  auto value = seed + 0x9e3779b97f4a7c15ull * (index + 1);
  value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
  value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
  return value ^ (value >> 31);
}

// What the calls share: the handles every call draws from and adds to, and the memory pointers
// point into.
class Pool {
public:
  Pool();

  // A handle for an argument of `object` (kNone for any), mostly one of that kind.
  Handle pick(ObjectType object, std::mt19937_64 &random);

  // A handle a call made, kept for later calls.
  void add(Handle handle);

  uint8_t *buffer() { return buffer_; }
  uintptr_t readOnly() const { return readOnly_; }
  uintptr_t absent() const { return absent_; }
  uintptr_t edge() const { return edge_; }

private:
  void make();

  std::mutex lock_;
  std::vector<std::pair<Handle, ObjectType>> handles_;
  std::vector<Handle> closed_;
  uint8_t *buffer_ = nullptr;
  uintptr_t readOnly_ = 0;
  uintptr_t absent_ = 0;
  uintptr_t edge_ = 0;
};

Pool::Pool() {
  auto *pages = static_cast<uint8_t *>(mmap(nullptr, kBuffer + 4 * kPage, PROT_READ | PROT_WRITE,
                                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  if (pages == MAP_FAILED) {
    abort();
  }
  buffer_ = pages;
  readOnly_ = reinterpret_cast<uintptr_t>(pages + kBuffer);
  (void)mprotect(pages + kBuffer, kPage, PROT_READ);
  absent_ = reinterpret_cast<uintptr_t>(pages + kBuffer + 2 * kPage);
  (void)munmap(pages + kBuffer + 2 * kPage, 2 * kPage);
  edge_ = absent_ - 16;
  make();
}

void Pool::make() {
  auto add = [&](Handle handle) {
    ObjectInfo info = {};
    if (static_cast<uint64_t>(handle) &&
        base::objectInfo(handle, &info) == SystemCallError::kSuccess) {
      handles_.push_back({handle, info.type});
    }
  };
  for (int count = 0; count < 4; ++count) {
    ChannelHandle one, other;
    if (base::channelCreate(&one, &other) == SystemCallError::kSuccess) {
      add(one);
      add(other);
    }
    EventHandle first, second;
    if (base::eventCreate(&first, &second) == SystemCallError::kSuccess) {
      add(first);
      add(second);
    }
    PagesetHandle pageset;
    if (base::pagesetCreate(kPage * (count + 1), 0, &pageset) == SystemCallError::kSuccess) {
      add(pageset);
    }
    PortHandle port;
    if (base::portCreate(&port) == SystemCallError::kSuccess) {
      add(port);
    }
    TimerHandle timer;
    if (base::timerCreate(&timer) == SystemCallError::kSuccess) {
      add(timer);
    }
    uintptr_t start = 0;
    VmarHandle vmar;
    if (base::vmarReserve(kCurrentAddressSpace, 16 * kPage, 0, &start, &vmar) ==
        SystemCallError::kSuccess) {
      add(vmar);
    }
  }
  for (auto reserved :
       {Handle(kCurrentProcess), Handle(kCurrentThread), Handle(kCurrentAddressSpace)}) {
    Handle duplicate;
    if (base::handleDuplicate(reserved, kSameRights, &duplicate) == SystemCallError::kSuccess) {
      add(duplicate);
    }
  }
}

Handle Pool::pick(ObjectType object, std::mt19937_64 &random) {
  std::lock_guard held(lock_);
  auto roll = random() % 32;
  if (roll == 0) {
    return Handle(0);
  }
  if (roll == 1) {
    return Handle(random());
  }
  if (roll == 2) {
    static const Handle kReserved[] = {Handle(kCurrentProcess), Handle(kCurrentThread),
                                       Handle(kCurrentAddressSpace)};
    return kReserved[random() % 3];
  }
  if ((roll == 3) && !closed_.empty()) {
    return closed_[random() % closed_.size()];
  }

  std::vector<size_t> matching;
  for (size_t index = 0; index < handles_.size(); ++index) {
    if ((object == ObjectType::kNone) || (handles_[index].second == object)) {
      matching.push_back(index);
    }
  }
  if (matching.empty() || (roll < 6)) {
    return handles_.empty() ? Handle(0) : handles_[random() % handles_.size()].first;
  }
  return handles_[matching[random() % matching.size()]].first;
}

void Pool::add(Handle handle) {
  ObjectInfo info = {};
  if (base::objectInfo(handle, &info) != SystemCallError::kSuccess) {
    return;
  }
  std::lock_guard held(lock_);
  handles_.push_back({handle, info.type});
  while (handles_.size() > kMaximumPool) {
    auto gone = handles_.begin() + static_cast<ptrdiff_t>(handles_.size() / 2);
    closed_.push_back(gone->first);
    (void)base::handleClose(gone->first);
    handles_.erase(gone);
  }
}

// One thread's calls.
class Caller {
public:
  Caller(Pool &pool, uint64_t seed, bool verbose) : pool_(pool), seed_(seed), verbose_(verbose) {}

  // False once a call is answered kUnexpected, or a number naming none not kNoCall.
  bool call(uint64_t index);

private:
  uint64_t integer(std::mt19937_64 &random, uint32_t size);
  long pointer(std::mt19937_64 &random, size_t size, bool written, uint8_t *&into);

  Pool &pool_;
  uint64_t seed_;
  bool verbose_;
  std::vector<const Call *> calls_;
};

uint64_t Caller::integer(std::mt19937_64 &random, uint32_t size) {
  static constexpr uint64_t kEdges[] = {0, 1, 2, 7, 8, 63, 64, 4095, 4096, 4097, 65536, 1u << 20};
  uint64_t value;
  switch (random() % 6) {
  case 0:
    value = kEdges[random() % std::size(kEdges)];
    break;
  case 1:
    value = ~uint64_t{0};
    break;
  case 2:
    value = uint64_t{1} << (random() % 64);
    break;
  case 3:
    value = random();
    break;
  default:
    value = random() % 32;
    break;
  }
  if ((size < 8) && (random() % 8)) {
    value &= (uint64_t{1} << (size * 8)) - 1;
  }
  return value;
}

long Caller::pointer(std::mt19937_64 &random, size_t size, bool written, uint8_t *&into) {
  into = nullptr;
  switch (random() % 16) {
  case 0:
    return 0;
  case 1:
    return static_cast<long>(pool_.absent());
  case 2:
    return static_cast<long>(pool_.readOnly());
  case 3:
    return static_cast<long>(kUserLimit + (random() % (1u << 20)) * 8);
  case 4:
    return static_cast<long>(0xffff800000000000ull + (random() % (1u << 20)) * 8);
  case 5:
    return static_cast<long>(pool_.edge());
  case 6:
    return static_cast<long>(random() % 4096);
  default: {
    size = std::min(size, kBuffer);
    auto at = (random() % (kBuffer - size + 1)) & ~uintptr_t{7};
    into = pool_.buffer() + at;
    if (!written || (random() % 2)) {
      for (size_t byte = 0; byte < size; ++byte) {
        into[byte] = static_cast<uint8_t>(random() % 4 ? 0 : random());
      }
    }
    return reinterpret_cast<long>(into);
  }
  }
}

bool Caller::call(uint64_t index) {
  if (calls_.empty()) {
    for (const auto &call : kCalls) {
      if (!leftOut(call)) {
        calls_.push_back(&call);
      }
    }
  }

  std::mt19937_64 random(mix(seed_, index));

  // One in 256 to number zero or one past the last, which name no call.
  if (random() % 256 == 0) {
    long values[6] = {};
    for (auto &value : values) {
      value = static_cast<long>(random());
    }
    auto number = (random() % 2) ? 0 : static_cast<long>(kSystemCallLimit + random() % 16);
    if (static_cast<SystemCallError>(trap(number, values)) != SystemCallError::kNoCall) {
      base::logError("Fuzz: system call number %ld, which names no call, was not answered kNoCall.",
                     number);
      return false;
    }
    return true;
  }

  const auto &call = *calls_[random() % calls_.size()];
  long values[6] = {};
  uint8_t *written[6] = {};
  for (size_t at = 0; at < 6 && call.arguments[at].name; ++at) {
    const auto &argument = call.arguments[at];
    switch (argument.kind) {
    case Kind::kHandle:
      values[at] = static_cast<long>(static_cast<uint64_t>(pool_.pick(argument.object, random)));
      break;
    case Kind::kRights:
      values[at] =
          static_cast<long>(random() % 4 ? static_cast<uint64_t>(kSameRights) : random() % 0x400);
      break;
    case Kind::kPointer:
      values[at] = pointer(random, argument.size, argument.written, written[at]);
      break;
    case Kind::kBuffer:
    case Kind::kText: {
      // A length after it is this one's, mostly.
      auto length = (random() % 4) ? random() % 512 : random() % kBuffer;
      values[at] = pointer(random, length, argument.written, written[at]);
      if ((at + 1 < 6) && call.arguments[at + 1].name) {
        const auto &next = call.arguments[at + 1];
        if (next.kind == Kind::kInteger && (random() % 4)) {
          values[at + 1] = static_cast<long>(length);
          ++at;
        } else if ((next.kind == Kind::kPointer) && (next.size == sizeof(size_t)) &&
                   (random() % 4)) {
          auto *count = pool_.buffer() + kBuffer - 64 - 8 * at;
          memcpy(count, &length, sizeof(length));
          values[at + 1] = reinterpret_cast<long>(count);
          written[at + 1] = count;
          ++at;
        }
      }
      break;
    }
    case Kind::kEnum:
      values[at] =
          static_cast<long>((random() % 8) ? random() % 12 : integer(random, argument.size));
      break;
    case Kind::kBool:
      values[at] = static_cast<long>((random() % 8) ? random() % 2 : random());
      break;
    case Kind::kDeadline: {
      static constexpr uint64_t kNever = ~uint64_t{0};
      auto roll = random() % 64;
      values[at] = static_cast<long>(roll < 24   ? 0
                                     : roll < 55 ? monotonic() + random() % 5000000
                                     : roll < 63 ? monotonic() + 50000000
                                                 : kNever);
      break;
    }
    case Kind::kInteger:
      values[at] = static_cast<long>(integer(random, argument.size));
      break;
    }
  }

  if (verbose_) {
    base::logInfo("Fuzz: call %llu: %s(%#lx, %#lx, %#lx, %#lx, %#lx, %#lx)",
                  static_cast<unsigned long long>(index), call.name, values[0], values[1],
                  values[2], values[3], values[4], values[5]);
  }

  auto status = static_cast<SystemCallError>(trap(call.number, values));
  if (status == SystemCallError::kUnexpected) {
    base::logError("Fuzz: system call %llu of seed %llu, %s(%#lx, %#lx, %#lx, %#lx, %#lx, %#lx), "
                   "was answered kUnexpected.",
                   static_cast<unsigned long long>(index), static_cast<unsigned long long>(seed_),
                   call.name, values[0], values[1], values[2], values[3], values[4], values[5]);
    return false;
  }

  // Handles a call wrote out join the pool.
  if (status == SystemCallError::kSuccess) {
    for (size_t at = 0; at < 6 && call.arguments[at].name; ++at) {
      const auto &argument = call.arguments[at];
      if (argument.kind == Kind::kPointer && argument.written && written[at] &&
          argument.object != ObjectType::kNone) {
        uint64_t value = 0;
        memcpy(&value, written[at], sizeof(value));
        pool_.add(Handle(value));
      }
    }
  }
  return true;
}
} // namespace

int fuzzCalls(uint64_t seed, uint64_t calls, unsigned threads, bool verbose) {
  base::logInfo("Fuzz: system calls, seed %llu, %llu call(s) on %u thread(s).",
                static_cast<unsigned long long>(seed), static_cast<unsigned long long>(calls),
                threads);
  Pool pool;
  std::atomic<bool> unexpected = false;
  std::vector<std::thread> running;
  for (unsigned thread = 0; thread < threads; ++thread) {
    running.emplace_back([&, thread] {
      Caller caller(pool, mix(seed, thread), verbose);
      for (uint64_t index = 0; index < calls && !unexpected; ++index) {
        if (!caller.call(index)) {
          unexpected = true;
        }
      }
    });
  }
  for (auto &thread : running) {
    thread.join();
  }
  return unexpected ? 3 : 0;
}
} // namespace desktop::fuzz
