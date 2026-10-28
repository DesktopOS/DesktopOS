/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Address range allocator
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <new>
#include <optional>
#include <utility>
#include <vector>

namespace desktop::kernel {

// What a RangeAllocator charges its nodes to. The default charges nothing; an address space
// supplies one that charges its account (SpanCharge in address_space.h).
struct NoSpanCharge {
  bool take(size_t) { return true; }
  void give(size_t) {}
};

// Sorted, non-overlapping spans within a bounded address range. Adjacent spans with equal
// payloads merge. Address spaces use these for reservations; reservations use them for backing
// spans. Units are bytes; placement takes an alignment, and callers keep sizes and requested
// addresses to whatever granularity they need.
//
// The spans are the nodes of an AVL tree ordered by address, each also holding the first start,
// the last limit and the widest hole between two spans of its subtree. So lookup, every edit and
// finding the lowest hole that fits all take time logarithmic in the number of spans, apart from
// the spans an edit removes or adds. Lookup allocates nothing, since the page fault handler uses
// it.
//
// An edit allocates the nodes it may need, and charges them to `Charge`, before it changes
// anything, so an edit that throws leaves the allocator as it was. A refused charge throws
// std::bad_alloc, which a system call reports as kNoMemory.
template <typename Payload, typename Charge = NoSpanCharge> class RangeAllocator {
public:
  struct Span {
    uintptr_t start;
    uintptr_t limit;
    Payload payload;
  };

private:
  struct Node {
    Span span;
    Node *left = nullptr;
    Node *right = nullptr;
    Node *parent = nullptr;
    int height = 1;

    // Over the subtree: the first span's start, the last span's limit, and the widest hole between
    // two of its spans, zero if there is only one.
    uintptr_t lowest = 0;
    uintptr_t highest = 0;
    uintptr_t widest = 0;
  };

public:
  // Visits the spans in address order. Valid until the next edit.
  class Iterator {
  public:
    using iterator_category = std::forward_iterator_tag;
    using value_type = Span;
    using difference_type = std::ptrdiff_t;
    using pointer = const Span *;
    using reference = const Span &;

    Iterator() = default;

    const Span &operator*() const { return node_->span; }
    const Span *operator->() const { return &node_->span; }

    Iterator &operator++() {
      node_ = successor(node_);
      return *this;
    }

    bool operator==(const Iterator &other) const = default;

  private:
    friend class RangeAllocator;
    explicit Iterator(const Node *node) : node_(node) {}

    const Node *node_ = nullptr;
  };

  RangeAllocator() = default;
  RangeAllocator(const RangeAllocator &) = delete;
  RangeAllocator &operator=(const RangeAllocator &) = delete;
  ~RangeAllocator() { clear(); }

  // Sets the bounds to allocate from, discarding all existing spans.
  void reset(uintptr_t start, uintptr_t limit) {
    clear();
    start_ = start;
    limit_ = limit;
  }

  Iterator begin() const { return Iterator(root_ ? leftmost(root_) : nullptr); }
  Iterator end() const { return Iterator(); }

  // The spans overlapping [start, limit), in address order, so a loop over a range visits those
  // rather than every span.
  class Within {
  public:
    Iterator begin() const { return first_; }
    Iterator end() const { return last_; }

  private:
    friend class RangeAllocator;
    Within(Iterator first, Iterator last) : first_(first), last_(last) {}

    Iterator first_;
    Iterator last_;
  };

  Within within(uintptr_t start, uintptr_t limit) const {
    if (start >= limit) {
      return Within(end(), end());
    }

    // The first span not overlapping is the first starting at or after the limit: the one ending
    // after it, or the next if that one straddles it.
    auto last = followingNode(limit);
    if (last && (last->span.start < limit)) {
      last = successor(last);
    }

    return Within(Iterator(followingNode(start)), Iterator(last));
  }

  bool empty() const { return !root_; }
  size_t size() const { return count_; }
  uintptr_t start() const { return start_; }
  uintptr_t limit() const { return limit_; }

  // What nodes are charged to, for the owner to set up.
  Charge &charge() { return charge_; }

  // Bytes each span costs, which is what is charged for it.
  static constexpr size_t kSpanBytes = sizeof(Node);

  // Replaces every span in a range with `replacements`, which must tile the range exactly and in
  // order, or be empty to leave it free. Throws, changing nothing, if the nodes this needs cannot
  // be allocated or charged.
  void replace(uintptr_t start, size_t size, const std::vector<Span> &replacements) {
    assert(size && (size <= limit_) && (start >= start_) && (start <= limit_ - size));

    auto limit = start + size;
    auto cursor = start;
    for (const auto &span : replacements) {
      assert((span.start == cursor) && (span.start < span.limit) && (span.limit <= limit));
      cursor = span.limit;
    }
    assert(replacements.empty() || (cursor == limit));

    // A span reaching past both ends is split in two, which takes a node; spans entirely inside
    // the range give theirs back for the replacements to use.
    auto first = followingNode(start);
    auto split = first && (first->span.start < start) && (first->span.limit > limit);
    size_t inside = 0;
    for (auto node = first; node && (node->span.start < limit); node = successor(node)) {
      if ((node->span.start >= start) && (node->span.limit <= limit)) {
        ++inside;
      }
    }

    auto needed = replacements.size() + (split ? 1 : 0);
    Pool pool(*this, (needed > inside) ? needed - inside : 0);

    // Nothing below can fail.
    std::optional<Span> tail;
    if (split) {
      tail = Span{limit, first->span.limit, first->span.payload};
      first->span.limit = start;
      fixUp(first);
    } else {
      if (first && (first->span.start < start)) {
        first->span.limit = start;
        fixUp(first);
      }

      auto last = followingNode(limit);
      if (last && (last->span.start < limit)) {
        last->span.start = limit;
        fixUp(last);
      }
    }

    for (auto node = followingNode(start); node && (node->span.start < limit);
         node = followingNode(start)) {
      pool.put(unlink(node));
    }

    if (tail) {
      link(pool.take(std::move(*tail)));
    }

    for (const auto &span : replacements) {
      insert(span, pool);
    }
  }

  // Allocates the lowest free range that fits at a multiple of `alignment`, a power of two, or
  // returns zero if none does.
  //
  // Each candidate starts at least `gap` bytes after the preceding span, so running off the end of
  // one faults instead of reaching the next. The gap is part of choosing an address, not part of
  // the span, so allocateAt (where the caller chose the address) adds none.
  uintptr_t allocate(size_t size, size_t gap, size_t alignment, const Payload &payload) {
    return allocate(size, gap, alignment, payload, start_, limit_);
  }

  // As above, but preferring [from, ceiling): the lowest free range at or after `from` that ends by
  // `ceiling`, then the lowest that ends by `ceiling`, and only then the lowest anywhere. This is
  // how an address space places reservations from a random cursor while keeping clear of the part
  // of its arena it leaves for placement at an address.
  uintptr_t allocate(size_t size, size_t gap, size_t alignment, const Payload &payload,
                     uintptr_t from, uintptr_t ceiling) {
    auto address = findFree(size, gap, alignment, from, ceiling);
    if (!address && (from > start_)) {
      address = findFree(size, gap, alignment, start_, ceiling);
    }
    if (!address && (ceiling < limit_)) {
      address = findFree(size, gap, alignment, start_, limit_);
    }

    if (address) {
      Pool pool(*this, 1);
      insert(Span{address, address + size, payload}, pool);
    }

    return address;
  }

  // The address allocate would choose, without allocating it.
  //
  // For callers whose payload depends on the address: a mapping records the pageset offset of
  // address zero, which depends on where it lands. The payload must be right before inserting,
  // since it decides whether the span merges with its neighbour.
  uintptr_t findFree(size_t size, size_t gap, size_t alignment) const {
    return findFree(size, gap, alignment, start_, limit_);
  }

  // The lowest free range that starts at or after `floor` and ends by `ceiling`, or zero.
  uintptr_t findFree(size_t size, size_t gap, size_t alignment, uintptr_t floor,
                     uintptr_t ceiling) const {
    assert(alignment && !(alignment & (alignment - 1)));
    floor = std::max(floor, start_);
    ceiling = std::min(ceiling, limit_);
    if (!size || (floor >= ceiling)) {
      return 0;
    }

    Search search{size, gap, alignment, floor, ceiling};
    uintptr_t found = 0;
    if (root_) {
      if (search.within(*this, root_, start_, found)) {
        return found;
      }

      // After the last span, if a gap fits there at all.
      if (gap > limit_ - root_->highest) {
        return 0;
      }

      return search.fits(root_->highest + gap, limit_, found) ? found : 0;
    }

    return search.fits(start_, limit_, found) ? found : 0;
  }

  // Allocates at the caller's address. Parts of the range already carrying an equal payload are
  // left unchanged (so re-allocating over an identical allocation is free), and anything else in
  // the way is refused.
  //
  // Nothing is written until the whole range is known to be acceptable, so a failed call changes
  // nothing.
  bool allocateAt(uintptr_t start, size_t size, const Payload &payload) {
    // Arranged so neither comparison can wrap for a request larger than the range.
    if (!size || (size > limit_) || (start < start_) || (start > limit_ - size)) {
      return false;
    }

    auto limit = start + size;
    size_t holes = 0;
    auto cursor = start;
    for (auto node = followingNode(start); node && (node->span.start < limit);
         node = successor(node)) {
      if (!(node->span.payload == payload)) {
        return false;
      }

      holes += (node->span.start > cursor) ? 1 : 0;
      cursor = node->span.limit;
    }
    holes += (cursor < limit) ? 1 : 0;

    // The holes were found before anything changed, and filling one cannot close another.
    Pool pool(*this, holes);
    cursor = start;
    while (cursor < limit) {
      auto next = followingNode(cursor);
      if (next && (next->span.start <= cursor)) {
        cursor = next->span.limit;
        continue;
      }

      auto end = (next && (next->span.start < limit)) ? next->span.start : limit;
      insert(Span{cursor, end, payload}, pool);
      cursor = end;
    }

    return true;
  }

  // The span covering the address, or null. Const and allocation-free, since the page fault handler
  // calls it.
  const Span *find(uintptr_t address) const {
    for (auto node = root_; node;) {
      if (address < node->span.start) {
        node = node->left;
      } else if (address >= node->span.limit) {
        node = node->right;
      } else {
        return &node->span;
      }
    }

    return nullptr;
  }

  // The first span ending after the address: the only one that can contain it, otherwise the next
  // one. Null if there is none.
  const Span *following(uintptr_t address) const {
    auto node = followingNode(address);
    return node ? &node->span : nullptr;
  }

  // Frees the range, trimming and splitting spans it crosses. Parts already free are not an error.
  // Throws, changing nothing, only if a span must be split and the node cannot be allocated.
  void release(uintptr_t start, size_t size) {
    if (!size) {
      return;
    }

    replace(start, size, {});
  }

private:
  // Nodes an edit allocated before changing anything, and nodes it freed, to reuse or delete
  // afterwards. Spare nodes are chained through `left`.
  class Pool {
  public:
    Pool(RangeAllocator &owner, size_t count) : owner_(owner) {
      try {
        for (size_t i = 0; i < count; ++i) {
          if (!owner_.charge_.take(kSpanBytes)) {
            throw std::bad_alloc();
          }

          Node *node;
          try {
            node = new Node{};
          } catch (...) {
            owner_.charge_.give(kSpanBytes);
            throw;
          }

          node->left = spare_;
          spare_ = node;
        }
      } catch (...) {
        drain();
        throw;
      }
    }

    ~Pool() { drain(); }

    Pool(const Pool &) = delete;
    Pool &operator=(const Pool &) = delete;

    Node *take(Span span) {
      auto node = spare_;
      assert(node);
      spare_ = node->left;
      node->span = std::move(span);
      node->left = node->right = node->parent = nullptr;
      node->height = 1;
      return node;
    }

    void put(Node *node) {
      node->span = Span{};
      node->left = spare_;
      spare_ = node;
    }

  private:
    void drain() {
      while (spare_) {
        auto node = spare_;
        spare_ = node->left;
        delete node;
        owner_.charge_.give(kSpanBytes);
      }
    }

    RangeAllocator &owner_;
    Node *spare_ = nullptr;
  };

  // Finding the lowest hole that fits within [floor, ceiling), descending only into subtrees whose
  // holes could.
  struct Search {
    size_t size;
    size_t gap;
    size_t alignment;
    uintptr_t floor;
    uintptr_t ceiling;

    // Whether [candidate, candidate + size) fits below `end` and the ceiling, where candidate is
    // the first multiple of the alignment at or after both `cursor` and the floor. Arranged so
    // nothing wraps, since the bounds can be near the top of the address space.
    bool fits(uintptr_t cursor, uintptr_t end, uintptr_t &candidate) const {
      cursor = std::max(cursor, floor);
      end = std::min(end, ceiling);
      if (cursor >= end) {
        return false;
      }

      auto offset = (alignment - (cursor & (alignment - 1))) & (alignment - 1);
      if (offset >= end - cursor) {
        return false;
      }

      candidate = cursor + offset;
      return end - candidate >= size;
    }

    // Searches the holes of `node`'s subtree in address order, including the one before its first
    // span, which begins at `cursor`. False if none fits, or if the gap after a span reaches past
    // the end of the range, leaving no room after it.
    bool within(const RangeAllocator &owner, const Node *node, uintptr_t cursor,
                uintptr_t &found) const {
      // Every hole here ends by the subtree's last limit and starts at or after the cursor, so a
      // subtree wholly below the floor or above the ceiling has none to offer.
      if ((node->highest <= floor) || (cursor >= ceiling)) {
        return false;
      }

      // A hole between two spans must hold the gap and the size; the one before the subtree
      // already starts after its gap.
      auto leading = (node->lowest > cursor) && (node->lowest - cursor >= size);
      auto inner = (node->widest >= size) && (node->widest - size >= gap);
      if (!leading && !inner) {
        return false;
      }

      if (node->left) {
        if (within(owner, node->left, cursor, found)) {
          return true;
        }

        if (gap > owner.limit_ - node->left->highest) {
          return false;
        }
        cursor = node->left->highest + gap;
      }

      if (fits(cursor, node->span.start, found)) {
        return true;
      }

      if (!node->right || (gap > owner.limit_ - node->span.limit)) {
        return false;
      }

      return within(owner, node->right, node->span.limit + gap, found);
    }
  };

  static int height(const Node *node) { return node ? node->height : 0; }

  static Node *leftmost(Node *node) {
    while (node->left) {
      node = node->left;
    }
    return node;
  }

  static const Node *successor(const Node *node) {
    if (node->right) {
      return leftmost(node->right);
    }

    while (node->parent && (node == node->parent->right)) {
      node = node->parent;
    }
    return node->parent;
  }

  static Node *successor(Node *node) {
    return const_cast<Node *>(successor(static_cast<const Node *>(node)));
  }

  static const Node *predecessor(const Node *node) {
    if (node->left) {
      node = node->left;
      while (node->right) {
        node = node->right;
      }
      return node;
    }

    while (node->parent && (node == node->parent->left)) {
      node = node->parent;
    }
    return node->parent;
  }

  static Node *predecessor(Node *node) {
    return const_cast<Node *>(predecessor(static_cast<const Node *>(node)));
  }

  Node *followingNode(uintptr_t address) const {
    Node *best = nullptr;
    for (auto node = root_; node;) {
      if (node->span.limit > address) {
        best = node;
        node = node->left;
      } else {
        node = node->right;
      }
    }
    return best;
  }

  // Recomputes a node's height and summary from its children.
  static void update(Node *node) {
    auto left = node->left;
    auto right = node->right;
    node->height = 1 + std::max(height(left), height(right));
    node->lowest = left ? left->lowest : node->span.start;
    node->highest = right ? right->highest : node->span.limit;

    uintptr_t widest = 0;
    if (left) {
      widest = std::max({widest, left->widest, node->span.start - left->highest});
    }
    if (right) {
      widest = std::max({widest, right->widest, right->lowest - node->span.limit});
    }
    node->widest = widest;
  }

  void replaceChild(Node *parent, Node *from, Node *to) {
    if (!parent) {
      root_ = to;
    } else if (parent->left == from) {
      parent->left = to;
    } else {
      parent->right = to;
    }

    if (to) {
      to->parent = parent;
    }
  }

  Node *rotateLeft(Node *node) {
    auto right = node->right;
    node->right = right->left;
    if (right->left) {
      right->left->parent = node;
    }

    replaceChild(node->parent, node, right);
    right->left = node;
    node->parent = right;
    update(node);
    update(right);
    return right;
  }

  Node *rotateRight(Node *node) {
    auto left = node->left;
    node->left = left->right;
    if (left->right) {
      left->right->parent = node;
    }

    replaceChild(node->parent, node, left);
    left->right = node;
    node->parent = left;
    update(node);
    update(left);
    return left;
  }

  // Restores the balance of a subtree whose children's heights differ by at most two, and returns
  // its new root.
  Node *rebalance(Node *node) {
    auto balance = height(node->left) - height(node->right);
    if (balance > 1) {
      if (height(node->left->left) < height(node->left->right)) {
        rotateLeft(node->left);
      }
      return rotateRight(node);
    }

    if (balance < -1) {
      if (height(node->right->right) < height(node->right->left)) {
        rotateRight(node->right);
      }
      return rotateLeft(node);
    }

    update(node);
    return node;
  }

  // Rebalances and resummarizes from a changed node up to the root.
  void fixUp(Node *node) {
    while (node) {
      node = rebalance(node)->parent;
    }
  }

  // Adds a node whose span overlaps nothing, without merging.
  void link(Node *node) {
    Node *parent = nullptr;
    for (auto at = root_; at;) {
      parent = at;
      at = (node->span.start < at->span.start) ? at->left : at->right;
    }

    node->parent = parent;
    if (!parent) {
      root_ = node;
    } else if (node->span.start < parent->span.start) {
      parent->left = node;
    } else {
      parent->right = node;
    }

    update(node);
    fixUp(parent);
    ++count_;
  }

  // Removes a node's span from the tree and returns a node no longer in it, which is that node or,
  // if it had two children, its successor, whose span moved into it.
  Node *unlink(Node *node) {
    if (node->left && node->right) {
      auto next = leftmost(node->right);
      node->span = std::move(next->span);
      node = next;
    }

    auto child = node->left ? node->left : node->right;
    auto parent = node->parent;
    replaceChild(parent, node, child);
    fixUp(parent);
    --count_;
    return node;
  }

  // Adds a span over free addresses, merging it with a neighbour carrying an equal payload. Takes a
  // node from the pool only if it merges with neither.
  void insert(const Span &span, Pool &pool) {
    auto next = followingNode(span.start);
    assert(!next || (next->span.start >= span.limit));
    auto previous = next ? predecessor(next) : (root_ ? rightmostNode() : nullptr);

    auto joinsPrevious = previous && (previous->span.limit == span.start) &&
                         (previous->span.payload == span.payload);
    auto joinsNext =
        next && (next->span.start == span.limit) && (next->span.payload == span.payload);

    if (joinsPrevious && joinsNext) {
      // unlink can move a span between nodes, but only `next`'s successor's into `next`, so
      // `previous` still holds its own. Its summary changed before unlink resummarized only the
      // path above the node it removed, so it is fixed up after.
      previous->span.limit = next->span.limit;
      pool.put(unlink(next));
      fixUp(previous);
      return;
    }

    if (joinsPrevious) {
      previous->span.limit = span.limit;
      fixUp(previous);
      return;
    }

    if (joinsNext) {
      next->span.start = span.start;
      fixUp(next);
      return;
    }

    link(pool.take(span));
  }

  Node *rightmostNode() const {
    auto node = root_;
    while (node->right) {
      node = node->right;
    }
    return node;
  }

  void clear() {
    // Iteratively, so a tree of any shape needs no stack: descend to a leaf, free it, and go back
    // to its parent.
    auto node = root_;
    while (node) {
      if (node->left) {
        node = node->left;
      } else if (node->right) {
        node = node->right;
      } else {
        auto parent = node->parent;
        if (parent) {
          (parent->left == node ? parent->left : parent->right) = nullptr;
        }
        delete node;
        charge_.give(kSpanBytes);
        node = parent;
      }
    }

    root_ = nullptr;
    count_ = 0;
  }

  Node *root_ = nullptr;
  size_t count_ = 0;
  uintptr_t start_ = 0;
  uintptr_t limit_ = 0;
  Charge charge_;
};
} // namespace desktop::kernel
