/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel objects
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/error.h>
#include <base/handle.h>
#include <base/system/object.h>
#include <stdint.h>

// Ref types borrow typed handles; Owned<Ref> adds ownership and closes on destruction.
// Functions that only use an object accept its Ref type. Reserved current-object
// handles and the base library's processVmar are borrowed references.
namespace desktop::base {

template <typename Ref> class Owned;

// The non-owning reference. Tag is the handle kind and Self the deriving class, so duplicate()
// returns the derived type.
template <typename Tag, typename Self> class ObjectRef {
public:
  using HandleType = TypedHandle<Tag>;
  using Rights = typename RightsOf<Tag>::Type;

  // The object type for this handle kind, to check against the type a HandleInfo reports for a
  // received handle.
  static constexpr ObjectType kType = ObjectTypeOf<Tag>::kValue;

  // ObjectRef is itself the public value wrapper; direct construction is intentional despite CRTP.
  constexpr ObjectRef() = default; // NOLINT(bugprone-crtp-constructor-accessibility)

  // Implicit: a reference is only a handle, and the reserved handles in <base/system/handle.h>
  // should be accepted as-is wherever a reference is. Owned's constructor is explicit because it
  // takes responsibility for closing.
  constexpr ObjectRef(HandleType handle) // NOLINT(bugprone-crtp-constructor-accessibility)
      : handle_(handle) {}

  constexpr HandleType handle() const { return handle_; }

  // Implicit, so a wrapper can be passed to the system call it wraps and to calls this layer does
  // not wrap yet. The kind is kept, so this is not the erasure the typed handles prevent. Closing
  // an owning wrapper this way is refused; see handleClose below Owned.
  constexpr operator HandleType() const { return handle_; }

  // Necessary but not sufficient, as with Handle::isValid.
  constexpr bool valid() const { return handle_.isValid(); }

  // Another handle to the same object with `rights`, which must be a subset of this one's.
  Owned<Self> duplicate(Rights rights) const { return duplicateWith(HandleRights(rights)); }

  // Another handle to the same object with this one's rights.
  Owned<Self> duplicate() const { return duplicateWith(kSameRights); }

  // What the handle refers to: equal for two handles exactly when they refer to the same object.
  // A process's or thread's is its process or thread ID.
  uint64_t id() const { return info().id; }

  // What the kernel reports about the object and this handle's rights; see objectInfo in
  // <base/system/object.h>. The member of the union for this kind is the one filled in.
  ObjectInfo info() const {
    ObjectInfo value;
    check(objectInfo(handle_, &value));
    return value;
  }

  // Requests packets on `port` with `key` for `signals`, as `options` says. The packet's status
  // says whether a signal fired or the binding was cancelled; see <base/system/object.h> for what
  // each signal means and how the options change when a binding reports.
  void waitAsync(PortHandle port, uintptr_t key, uint32_t signals = kSignalReady,
                 uint32_t options = 0) const {
    check(objectWaitAsync(handle_, port, key, signals, options));
  }

  // The object's signals now.
  uint32_t signals() const {
    uint32_t value = 0;
    check(objectSignals(handle_, &value));
    return value;
  }

  // Cancels the binding. True if removed before producing anything; false if a packet is already on
  // its way, which cannot be recalled, so one more packet should be expected on that key.
  bool waitCancel(PortHandle port, uintptr_t key) const {
    auto error = objectWaitCancel(handle_, port, key);
    if (error == SystemCallError::kNotReady) {
      return false;
    }

    check(error);
    return true;
  }

protected:
  HandleType handle_;

private:
  Owned<Self> duplicateWith(HandleRights rights) const {
    Handle value;
    check(handleDuplicate(handle_, rights, &value));
    HandleType duplicated(static_cast<uint64_t>(value));

    // Built from a copy of this rather than the handle alone, so anything the derived reference
    // holds besides the handle (a reservation's extent) is kept.
    Owned<Self> result;
    static_cast<Self &>(result) = static_cast<const Self &>(*this);
    result.handle_ = duplicated;

    return result;
  }
};

// Adds ownership to a reference. Move-only: two owners of one handle would close it twice, and the
// second close could hit a reused slot.
template <typename Ref> class Owned : public Ref {
public:
  using HandleType = typename Ref::HandleType;

  Owned() = default;

  // Takes ownership of an already open handle, such as one received in a channel message or
  // returned by a call this layer does not wrap.
  explicit Owned(HandleType handle) : Ref(handle) {}

  // Takes ownership from a reference, including what it holds besides the handle (a reservation's
  // extent). Used by the factories below, the only callers that know both.
  explicit Owned(const Ref &reference) : Ref(reference) {}

  Owned(Owned &&other) noexcept : Ref(other) { other.handle_ = HandleType(); }

  Owned &operator=(Owned &&other) noexcept {
    if (this != &other) {
      closeQuietly();
      static_cast<Ref &>(*this) = other;
      other.handle_ = HandleType();
    }

    return *this;
  }

  Owned(const Owned &) = delete;
  Owned &operator=(const Owned &) = delete;

  ~Owned() { closeQuietly(); }

  // Releases ownership without closing, for handles passed to something that takes ownership
  // (channelWrite and processCreate both do).
  HandleType release() {
    auto handle = this->handle_;
    this->handle_ = HandleType();

    return handle;
  }

  // Closes now and reports errors, which the destructor cannot. Closing an invalid handle does
  // nothing, so this is safe to call twice and on a moved-from wrapper.
  void close() {
    if (this->handle_.isValid()) {
      auto handle = this->handle_;

      // Cleared first, so the destructor does not close again.
      this->handle_ = HandleType();
      check(handleClose(handle));
    }
  }

  // Replaces the handle with one to the same object carrying only `rights`, which must be a subset
  // of its own, as before sending it somewhere that should have less. Needs no kDuplicate, unlike
  // duplicate(). See handleReplace.
  void replace(typename Ref::Rights rights) {
    check(handleReplace(this->handle_, rights, &this->handle_));
  }

  // Closes the current handle and takes ownership of `handle`.
  void reset(HandleType handle = HandleType()) {
    if (!(this->handle_ == handle)) {
      closeQuietly();
      this->handle_ = handle;
    }
  }

private:
  // The destructor's close. Throwing from a destructor during unwinding would terminate, and there
  // is nobody to report to; close() is for callers who want the error.
  void closeQuietly() {
    if (this->handle_.isValid()) {
      handleClose(this->handle_);
      this->handle_ = HandleType();
    }
  }
};

// Closing an owner's handle behind its back would leave it holding the number, which its destructor
// would close again, by then perhaps another object's. An owner is closed with close() or reset().
template <typename Ref> SystemCallError handleClose(const Owned<Ref> &) = delete;

// A handle of any kind, for code that carries handles on without using them, such as the handles a
// launch gives a new process. Code that uses an object holds its typed reference instead, which
// info() can confirm the kind for.
class HandleRef {
public:
  using HandleType = Handle;
  using Rights = HandleRights;

  constexpr HandleRef() = default;
  constexpr HandleRef(Handle handle) : handle_(handle) {}

  constexpr Handle handle() const { return handle_; }
  constexpr bool valid() const { return handle_.isValid(); }

  // What the kernel reports about the object, its kind among it; see objectInfo in
  // <base/system/object.h>.
  ObjectInfo info() const {
    ObjectInfo value;
    check(objectInfo(handle_, &value));
    return value;
  }

protected:
  Handle handle_;
};

using OwnedHandle = Owned<HandleRef>;
} // namespace desktop::base
