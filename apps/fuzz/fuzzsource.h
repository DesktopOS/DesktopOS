/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Where the service fuzzer's values come from
 *   Desktop Fuzzer
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <capnp/message.h>
#include <iterator>
#include <limits>
#include <random>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <type_traits>
#include <vector>

// What the headers tools/capnpc-fuzz.py writes call: a Source each struct's fill function draws its
// fields from, and the tables of each interface's methods. See fuzzing.md#service-interfaces.
namespace desktop::fuzz {

class Source;

// One method, as the generated table lists it: building its parameters, and reading which handles
// a reply carries, as the interface each speaks or null, in the order the reply carries them.
struct Method {
  const char *name;
  uint16_t ordinal;
  bool oneWay;
  void (*build)(::capnp::MessageBuilder &message, Source &source);
  void (*results)(::capnp::MessageReader &message, std::vector<const char *> &into);
};

struct Interface {
  const char *name;
  uint64_t id;
  const Method *methods;
  size_t count;
};

// Draws one call's values from a generator seeded for that call alone, toward the edges: zero, one,
// the largest and smallest, lengths at a page and near the message limit, text no service expects,
// enumerants and union members past the last. Each handle field it is asked for goes to Handles,
// which says what to attach.
class Source {
public:
  class Handles {
  public:
    virtual ~Handles() = default;

    // A handle to carry where the schema declares `kind` (kNone for any), speaking `speaks` if a
    // channel. Ours to give away, or invalid for none.
    virtual Handle attach(ObjectType kind, const char *speaks, Source &source) = 0;
  };

  Source(uint64_t seed, Handles &handles) : random_(seed), handles_(handles) {}

  uint64_t next() { return random_(); }
  uint64_t below(uint64_t bound) { return bound ? next() % bound : 0; }
  bool oneIn(uint64_t count) { return below(count) == 0; }

  bool boolean() { return next() & 1; }

  template <typename T> T integer() {
    static_assert(std::is_integral_v<T>);
    using Wide = std::make_unsigned_t<T>;
    switch (below(10)) {
    case 0:
      return 0;
    case 1:
      return 1;
    case 2:
      return static_cast<T>(~Wide{0});
    case 3:
      return std::numeric_limits<T>::max();
    case 4:
      return std::numeric_limits<T>::min();
    case 5:
      return static_cast<T>(Wide{1} << below(sizeof(T) * 8));
    case 6: {
      static constexpr uint64_t kEdges[] = {4095, 4096, 4097, 65535, 65536, 65537, 1u << 20};
      return static_cast<T>(kEdges[below(std::size(kEdges))]);
    }
    case 7:
    case 8:
      return static_cast<T>(below(16));
    default:
      return static_cast<T>(next());
    }
  }

  template <typename T> T real() {
    switch (below(6)) {
    case 0:
      return 0;
    case 1:
      return -1;
    case 2:
      return std::numeric_limits<T>::infinity();
    case 3:
      return std::numeric_limits<T>::quiet_NaN();
    case 4:
      return std::numeric_limits<T>::max();
    default:
      return static_cast<T>(static_cast<double>(below(1u << 20)) / 1024.0);
    }
  }

  std::string text();
  std::vector<uint8_t> data();

  // A list's length: mostly a few, sometimes many, none once the message is large or deep.
  uint32_t count(unsigned depth);

  uint16_t enumerant(uint16_t count) {
    if (oneIn(16)) {
      return oneIn(2) ? count : static_cast<uint16_t>(next());
    }
    return static_cast<uint16_t>(below(count ? count : 1));
  }

  // Which member of a union to set, now and then one past the last, which sets none.
  unsigned choose(unsigned count) {
    return static_cast<unsigned>(below(count + (oneIn(16) ? 1 : 0)));
  }

  // Whether to fill a struct field, less often the deeper it is, never past depth 6.
  bool deeper(unsigned depth) { return (depth < 6) && (below(depth + 2) == 0 || depth == 0); }

  // A handle field's marker. Present, with the handle Handles gives appended to attached(), or
  // absent, or now and then a value that is neither.
  uint32_t handle(ObjectType kind, const char *speaks);

  std::vector<Handle> &attached() { return attached_; }

private:
  std::mt19937_64 random_;
  Handles &handles_;
  std::vector<Handle> attached_;

  // Roughly how many bytes of text, data and lists this call has drawn, which keeps most messages
  // under the 64 KiB a channel carries.
  size_t drawn_ = 0;
};
} // namespace desktop::fuzz
