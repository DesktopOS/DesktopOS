// What Chromium's VA-API delegates take from its vaapi_utils.h: a VA ID that is released when it is
// destroyed, and a VA buffer destroyed with it.
#pragma once
#include <base/functional/callback.h>
#include <base/logging.h>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <va/va.h>

namespace media {
// An ID, and how to release it, which it does as it is destroyed.
template <typename T> class ScopedID {
public:
  using ReleaseCB = base::OnceCallback<void(T)>;

  ScopedID(T id, ReleaseCB release) : id_(id), release_(std::move(release)) {
    static_assert(std::is_integral_v<T>);
    CHECK(release_);
  }
  ~ScopedID() { std::move(release_).Run(id_); }
  ScopedID(const ScopedID &) = delete;
  ScopedID &operator=(const ScopedID &) = delete;

  T id() const { return id_; }

private:
  const T id_;
  ReleaseCB release_;
};

// A picture the hardware decodes into, which goes back to whoever gave it when it is destroyed.
using VASurfaceHandle = ScopedID<VASurfaceID>;

// A buffer of a decode context, destroyed with it.
class ScopedVABuffer {
public:
  // A buffer of `size` bytes of `type` in `context`, or null when the driver gives none.
  static std::unique_ptr<ScopedVABuffer> Create(VADisplay display, VAContextID context,
                                                VABufferType type, size_t size);
  ~ScopedVABuffer();
  ScopedVABuffer(const ScopedVABuffer &) = delete;
  ScopedVABuffer &operator=(const ScopedVABuffer &) = delete;

  VABufferID id() const { return id_; }
  VABufferType type() const { return type_; }
  size_t size() const { return size_; }

private:
  ScopedVABuffer(VADisplay display, VABufferID id, VABufferType type, size_t size)
      : display_(display), id_(id), type_(type), size_(size) {}
  VADisplay display_;
  VABufferID id_;
  VABufferType type_;
  size_t size_;
};
} // namespace media
