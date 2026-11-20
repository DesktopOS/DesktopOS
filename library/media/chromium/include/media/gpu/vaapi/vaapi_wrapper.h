// The VaapiWrapper Chromium's VA-API delegates fill a decode context through, written for the
// system over libva: what the delegates ask of it, and creating and destroying the context, which
// the system's decoder (library/media/vaapi.cpp) does itself. Chromium's own, which also encodes,
// post-processes and shares surfaces, is not used. It belongs to one thread at a time.
#pragma once
#include <base/memory/raw_ptr.h>
#include <base/memory/ref_counted.h>
#include <cstddef>
#include <cstdint>
#include <media/base/encryption_scheme.h>
#include <media/gpu/vaapi/vaapi_utils.h>
#include <memory>
#include <ui/gfx/geometry/size.h>
#include <utility>
#include <va/va.h>
#include <vector>

namespace media {
enum class VAImplementation { kMesaGallium, kIntelI965, kIntelIHD, kOther, kInvalid };

class VaapiWrapper : public base::RefCountedThreadSafe<VaapiWrapper> {
public:
  // A wrapper decoding `profile` on `display`, which is initialized and outlives it, or null when
  // the driver does not decode it.
  static scoped_refptr<VaapiWrapper> Create(VADisplay display, VAProfile profile);

  // The system's one VA-API driver is radeonsi's, which is Mesa's Gallium driver.
  static VAImplementation GetImplementationType() { return VAImplementation::kMesaGallium; }

  VADisplay display() const { return display_; }
  VAContextID context() const { return context_; }

  // Creates the decode context, for pictures of `size` decoded into `surfaces`, destroying any it
  // had; false when the driver refuses.
  [[nodiscard]] bool CreateContext(const gfx::Size &size, std::vector<VASurfaceID> surfaces);
  void DestroyContext();

  // Copies `size` bytes of `data` into a new buffer of `type`, kept until the next
  // ExecuteAndDestroyPendingBuffers() or DestroyPendingBuffers(). On failure, destroys the
  // pending buffers.
  [[nodiscard]] bool SubmitBuffer(VABufferType type, size_t size, const void *data);
  template <typename T> [[nodiscard]] bool SubmitBuffer(VABufferType type, const T *data) {
    return SubmitBuffer(type, sizeof(T), data);
  }
  struct VABufferDescriptor {
    VABufferType type;
    size_t size;
    raw_ptr<const void, DanglingUntriaged> data;
  };
  [[nodiscard]] bool SubmitBuffers(const std::vector<VABufferDescriptor> &buffers);
  void DestroyPendingBuffers();
  // Decodes into `surface` with the pending buffers, and destroys them.
  [[nodiscard]] bool ExecuteAndDestroyPendingBuffers(VASurfaceID surface);

  // A buffer the caller keeps, of the decode context.
  std::unique_ptr<ScopedVABuffer> CreateVABuffer(VABufferType type, size_t size);
  // Copies each descriptor's data into the buffer with it, and decodes into `surface` with them.
  [[nodiscard]] bool
  MapAndCopyAndExecute(VASurfaceID surface,
                       const std::vector<std::pair<VABufferID, VABufferDescriptor>> &buffers);

  // Protected content, which the system does not decode: there is never a session.
  bool CreateProtectedSession(EncryptionScheme, const std::vector<uint8_t> &,
                              std::vector<uint8_t> *) {
    return false;
  }
  bool IsProtectedSessionDead() { return false; }
  void DestroyProtectedSession() {}

private:
  friend class base::RefCountedThreadSafe<VaapiWrapper>;
  VaapiWrapper(VADisplay display, VAConfigID config) : display_(display), config_(config) {}
  ~VaapiWrapper();
  bool execute(VASurfaceID surface, const std::vector<VABufferID> &buffers);

  VADisplay display_;
  VAConfigID config_;
  VAContextID context_ = VA_INVALID_ID;
  std::vector<VABufferID> pending_;
};
} // namespace media
