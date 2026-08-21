/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel objects
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/error.h>
#include <base/handle.h>
#include <base/system/object.h>
#include <stdint.h>

// What every kind of kernel object has in common, and where a handle comes to be owned.
//
// The split is the one <base/system/handle.h> already makes between Handle and TypedHandle:
// operations live on a reference, which is a handle and nothing else and does not close it, and
// ownership is a type derived from that reference which adds a destructor. So Vmar converts to
// VmarRef for free and the slice has nothing to lose, and a function that only means to use a
// reservation takes the reference -- which the caller can hand it whether or not the caller is the
// one that will close it.
//
// The reserved handles are why the two are separate types rather than one type with a flag.
// kCurrentProcess and its two siblings name no table entry and answering handleClose for one is
// kInvalid, and the reservation behind base::processVmar belongs to the base library; each of them
// is a reference and none of them can be anything else.
namespace desktop::base {

template <typename Ref> class Owned;

// The reference half. Tag is the handle's kind and Self is the reference deriving from this, which
// is what lets duplicate() hand back the derived type rather than something a caller has to cast.
template <typename Tag, typename Self> class ObjectRef {
public:
  using HandleType = TypedHandle<Tag>;
  using Rights = typename RightsOf<Tag>::Type;

  // What a handle of this kind names, for checking against the type a HandleInfo carried back from
  // a channel.
  static constexpr ObjectType kType = ObjectTypeOf<Tag>::kValue;

  // ObjectRef is itself the public value wrapper; direct construction is intentional despite CRTP.
  constexpr ObjectRef() = default; // NOLINT(bugprone-crtp-constructor-accessibility)

  // Implicit, because a reference is a handle and nothing else: making one is naming what is
  // already there, and the reserved handles in <base/system/handle.h> are constants of the handle
  // type that every call taking a reference should accept as they are. Owned's constructor is
  // explicit for the opposite reason -- it is the point where something becomes responsible for
  // closing what the handle names.
  constexpr ObjectRef(HandleType handle) // NOLINT(bugprone-crtp-constructor-accessibility)
      : handle_(handle) {}

  constexpr HandleType handle() const { return handle_; }

  // Implicit, so that every wrapper is an argument to the system call it wraps and to any call this
  // layer has not grown a member for yet. It is not the erasure the typed handles exist to prevent
  // -- the kind is kept -- and the price is that handleClose(vmar) compiles for an owning wrapper,
  // whose destructor then answers kBadFile for a handle it no longer names.
  constexpr operator HandleType() const { return handle_; }

  // Necessary rather than sufficient, exactly as Handle::isValid is.
  constexpr bool valid() const { return handle_.isValid(); }

  // Another handle naming the same object, carrying `rights`, which must be rights this one has.
  Owned<Self> duplicate(Rights rights) const {
    HandleType duplicated;
    check(handleDuplicate(handle_, rights, &duplicated));

    // Built from a copy of this rather than from the handle alone, so that whatever the derived
    // reference carries beside the handle -- a reservation's extent, a pageset's size -- comes with
    // it. The two handles name one object, so they describe the same one.
    Owned<Self> result;
    static_cast<Self &>(result) = static_cast<const Self &>(*this);
    result.handle_ = duplicated;

    return result;
  }

  // Asks to be told on `port`, under `key`, when this becomes ready. The packet's status is what
  // says whether it became ready or was taken away; see <base/system/object.h> for what ready means
  // for each kind of object.
  void waitAsync(PortHandle port, uintptr_t key, long options = 0) const {
    check(objectWaitAsync(handle_, port, key, options));
  }

  // Takes the binding back, naming it the way it was made. True when it was removed before it
  // produced anything, false when a packet of it is already on its way -- which nothing can recall,
  // so a caller tearing something down still has one more packet to expect on that key.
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
};

// Ownership, added to any of the references. Move only: two of these naming one handle would be two
// closes, and the second is a slot the kernel may have handed out again.
template <typename Ref> class Owned : public Ref {
public:
  using HandleType = typename Ref::HandleType;

  Owned() = default;

  // Takes ownership of a handle that is already open, which is what a handle arriving in a channel
  // message or coming back from a call this layer does not wrap yet needs.
  explicit Owned(HandleType handle) : Ref(handle) {}

  // The same for a reference, taking on whatever it describes beside the handle as well -- a
  // reservation's extent, a pageset's size. It is how the factories below hand back what they made,
  // being the only callers that know both.
  explicit Owned(const Ref &reference) : Ref(reference) {}

  Owned(Owned &&other) noexcept : Ref(other) { other.handle_ = HandleType(); }

  Owned &operator=(Owned &&other) noexcept {
    if (this != &other) {
      discard();
      static_cast<Ref &>(*this) = other;
      other.handle_ = HandleType();
    }

    return *this;
  }

  Owned(const Owned &) = delete;
  Owned &operator=(const Owned &) = delete;

  ~Owned() { discard(); }

  // Gives up ownership without closing, for a handle being handed to something that will close it:
  // channelWrite and processCreate both move what they are given.
  HandleType release() {
    auto handle = this->handle_;
    this->handle_ = HandleType();

    return handle;
  }

  // Closes early and reports, which the destructor cannot. Closing an invalid handle does nothing
  // rather than raising, so this is safe to call twice and safe to call on a moved-from wrapper.
  void close() {
    if (this->handle_.isValid()) {
      auto handle = this->handle_;

      // Cleared first, so that a close this reports on is not one the destructor tries again.
      this->handle_ = HandleType();
      check(handleClose(handle));
    }
  }

  // Closes what is held and takes the given handle instead.
  void reset(HandleType handle = HandleType()) {
    if (!(this->handle_ == handle)) {
      discard();
      this->handle_ = handle;
    }
  }

private:
  // What the destructor does. A destructor that throws while an exception is already unwinding is
  // std::terminate, and there is nobody to tell in any case: whoever is leaving the scope is
  // leaving it either way. close() is the form for a caller that wants to hear about it.
  void discard() {
    if (this->handle_.isValid()) {
      handleClose(this->handle_);
      this->handle_ = HandleType();
    }
  }
};
} // namespace desktop::base
