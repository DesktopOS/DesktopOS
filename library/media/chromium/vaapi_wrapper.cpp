// The VaapiWrapper Chromium's VA-API delegates fill a decode context through, over libva; see
// include/media/gpu/vaapi/vaapi_wrapper.h.
#include <cstring>
#include <media/gpu/vaapi/vaapi_wrapper.h>

namespace media {

std::unique_ptr<ScopedVABuffer> ScopedVABuffer::Create(VADisplay display, VAContextID context,
                                                       VABufferType type, size_t size) {
  VABufferID id = VA_INVALID_ID;
  if (vaCreateBuffer(display, context, type, static_cast<unsigned>(size), 1, nullptr, &id) !=
      VA_STATUS_SUCCESS) {
    return nullptr;
  }
  return std::unique_ptr<ScopedVABuffer>(new ScopedVABuffer(display, id, type, size));
}

ScopedVABuffer::~ScopedVABuffer() { vaDestroyBuffer(display_, id_); }

scoped_refptr<VaapiWrapper> VaapiWrapper::Create(VADisplay display, VAProfile profile) {
  VAConfigID config = VA_INVALID_ID;
  if (vaCreateConfig(display, profile, VAEntrypointVLD, nullptr, 0, &config) != VA_STATUS_SUCCESS) {
    return nullptr;
  }
  return scoped_refptr<VaapiWrapper>(new VaapiWrapper(display, config));
}

VaapiWrapper::~VaapiWrapper() {
  DestroyPendingBuffers();
  DestroyContext();
  vaDestroyConfig(display_, config_);
}

bool VaapiWrapper::CreateContext(const gfx::Size &size, std::vector<VASurfaceID> surfaces) {
  DestroyContext();
  return vaCreateContext(display_, config_, size.width(), size.height(), VA_PROGRESSIVE,
                         surfaces.data(), static_cast<int>(surfaces.size()),
                         &context_) == VA_STATUS_SUCCESS;
}

void VaapiWrapper::DestroyContext() {
  if (context_ != VA_INVALID_ID) {
    vaDestroyContext(display_, context_);
    context_ = VA_INVALID_ID;
  }
}

bool VaapiWrapper::SubmitBuffer(VABufferType type, size_t size, const void *data) {
  VABufferID id = VA_INVALID_ID;
  // libva copies the data into the buffer it makes.
  if (vaCreateBuffer(display_, context_, type, static_cast<unsigned>(size), 1,
                     const_cast<void *>(data), &id) != VA_STATUS_SUCCESS) {
    DestroyPendingBuffers();
    return false;
  }
  pending_.push_back(id);
  return true;
}

bool VaapiWrapper::SubmitBuffers(const std::vector<VABufferDescriptor> &buffers) {
  for (const auto &buffer : buffers) {
    if (!SubmitBuffer(buffer.type, buffer.size, buffer.data.get())) {
      return false;
    }
  }
  return true;
}

void VaapiWrapper::DestroyPendingBuffers() {
  for (auto id : pending_) {
    vaDestroyBuffer(display_, id);
  }
  pending_.clear();
}

bool VaapiWrapper::ExecuteAndDestroyPendingBuffers(VASurfaceID surface) {
  auto executed = execute(surface, pending_);
  DestroyPendingBuffers();
  return executed;
}

std::unique_ptr<ScopedVABuffer> VaapiWrapper::CreateVABuffer(VABufferType type, size_t size) {
  return ScopedVABuffer::Create(display_, context_, type, size);
}

bool VaapiWrapper::MapAndCopyAndExecute(
    VASurfaceID surface, const std::vector<std::pair<VABufferID, VABufferDescriptor>> &buffers) {
  std::vector<VABufferID> ids;
  for (const auto &[id, descriptor] : buffers) {
    void *mapped = nullptr;
    if (vaMapBuffer(display_, id, &mapped) != VA_STATUS_SUCCESS) {
      return false;
    }
    std::memcpy(mapped, descriptor.data.get(), descriptor.size);
    if (vaUnmapBuffer(display_, id) != VA_STATUS_SUCCESS) {
      return false;
    }
    ids.push_back(id);
  }
  return execute(surface, ids);
}

// Decodes a picture into `surface` with `buffers`. The decode goes on on the GPU; whoever reads the
// surface waits for it, as post-processing does (library/media/vaapi.cpp).
bool VaapiWrapper::execute(VASurfaceID surface, const std::vector<VABufferID> &buffers) {
  if (vaBeginPicture(display_, context_, surface) != VA_STATUS_SUCCESS) {
    return false;
  }
  auto rendered = vaRenderPicture(display_, context_, const_cast<VABufferID *>(buffers.data()),
                                  static_cast<int>(buffers.size())) == VA_STATUS_SUCCESS;
  // A picture begun is ended, rendered or not, so that the context can begin another.
  auto ended = vaEndPicture(display_, context_) == VA_STATUS_SUCCESS;
  return rendered && ended;
}
} // namespace media
