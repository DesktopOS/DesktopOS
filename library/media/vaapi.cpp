#include "units.h"
#include <algorithm>
#include <base/log.h>
#include <cstring>
#include <deque>
#include <media/media.h>
#include <memory>
#include <string>
#include <vector>

#include <unistd.h>
#include <va/va.h>
#include <va/va_desktop.h>
#include <va/va_drmcommon.h>
#include <va/va_vpp.h>

#include "media/gpu/av1_decoder.h"
#include "media/gpu/h264_decoder.h"
#include "media/gpu/h265_decoder.h"
#include "media/gpu/vaapi/av1_vaapi_video_decoder_delegate.h"
#include "media/gpu/vaapi/h264_vaapi_video_decoder_delegate.h"
#include "media/gpu/vaapi/h265_vaapi_video_decoder_delegate.h"
#include "media/gpu/vaapi/vaapi_decode_surface_handler.h"
#include "media/gpu/vaapi/vaapi_video_decoder_delegate.h"
#include "media/gpu/vaapi/vaapi_wrapper.h"
#include "media/gpu/vaapi/vp9_vaapi_video_decoder_delegate.h"
#include "media/gpu/vp9_decoder.h"

// Decoding on the GPU through VA-API, with Chromium's decoders, which parse the stream and keep its
// reference pictures, and its delegates, which fill VA-API's parameters from them
// (external/chromium, compiled against library/media/chromium). The decoded pictures stay on the
// GPU; drawing one has VA-API's post-processing scale it and convert it to RGB there, and reads
// back only the pixels drawn. See library/media/README.md#decoding-on-the-gpu.
namespace desktop::media {
namespace {

// How many pictures beyond the decoder's own references may be out of its hands at once: those
// waiting to be received, the one received last, which is valid until the decoder is next used,
// and those shared, which a player holds while it shows them and those decoded ahead.
constexpr size_t kOutside = 6;

// How many packets' times are remembered, by the number each packet's buffer is given.
constexpr size_t kStamps = 64;

void ignore(void *, const char *) {}

// An initialized VA-API display, terminated when it is destroyed: once the decoder and every
// surface of it have gone.
class Display {
public:
  // The display of the GPU this program may use, or null without one or a driver for it.
  static std::shared_ptr<Display> open() {
    auto display = vaGetDisplayDesktop();
    if (!display) {
      return nullptr;
    }
    // libva writes its messages, and the driver's, to standard error, where a helper has no one to
    // read them, and finding no driver is no error here. It calls the error callback without
    // checking it is set, so it is set to one that drops them.
    vaSetErrorCallback(display, ignore, nullptr);
    vaSetInfoCallback(display, ignore, nullptr);
    int major = 0, minor = 0;
    if (vaInitialize(display, &major, &minor) != VA_STATUS_SUCCESS) {
      vaTerminate(display);
      return nullptr;
    }
    return std::shared_ptr<Display>(new Display(display));
  }
  ~Display() { vaTerminate(display_); }
  Display(const Display &) = delete;
  Display &operator=(const Display &) = delete;
  VADisplay get() const { return display_; }

private:
  explicit Display(VADisplay display) : display_(display) {}
  VADisplay display_;
};

// A surface of the display, destroyed when the last picture, output or sharing holding it lets it
// go, which may be after the decoder has gone.
struct Surface {
  Surface(std::shared_ptr<Display> display, VASurfaceID id) : display(std::move(display)), id(id) {}
  ~Surface() { vaDestroySurfaces(display->get(), &id, 1); }
  Surface(const Surface &) = delete;
  Surface &operator=(const Surface &) = delete;
  std::shared_ptr<Display> display;
  VASurfaceID id;
};

// Copies `visible`, the part of `source` the picture shows, as media::copySamples() does: from
// the surface itself where the driver can derive an image of it, and through an image it copies
// into otherwise. False if the surface does not hold samples of `tenBits` as asked.
bool copySurfaceSamples(VADisplay display, VASurfaceID source, const VARectangle &visible,
                        bool tenBits, uint8_t *luma, size_t lumaStride, uint8_t *chroma,
                        size_t chromaStride) {
  if (vaSyncSurface(display, source) != VA_STATUS_SUCCESS) {
    return false;
  }
  auto fourcc = tenBits ? VA_FOURCC_P010 : VA_FOURCC_NV12;
  VAImage image{};
  auto derived = vaDeriveImage(display, source, &image) == VA_STATUS_SUCCESS;
  if (derived && (image.format.fourcc != fourcc)) {
    vaDestroyImage(display, image.image_id);
    derived = false;
  }
  if (!derived) {
    int count = vaMaxNumImageFormats(display);
    std::vector<VAImageFormat> formats(static_cast<size_t>(std::max(count, 0)));
    if (vaQueryImageFormats(display, formats.data(), &count) != VA_STATUS_SUCCESS) {
      return false;
    }
    auto found =
        std::find_if(formats.begin(), formats.begin() + count,
                     [fourcc](const VAImageFormat &each) { return each.fourcc == fourcc; });
    auto width = static_cast<int>(visible.x + visible.width);
    auto height = static_cast<int>(visible.y + visible.height);
    if (found == formats.begin() + count ||
        vaCreateImage(display, &*found, width, height, &image) != VA_STATUS_SUCCESS) {
      return false;
    }
    if (vaGetImage(display, source, 0, 0, static_cast<unsigned>(width),
                   static_cast<unsigned>(height), image.image_id) != VA_STATUS_SUCCESS) {
      vaDestroyImage(display, image.image_id);
      return false;
    }
  }
  void *mapped = nullptr;
  auto read =
      image.num_planes >= 2 && vaMapBuffer(display, image.buf, &mapped) == VA_STATUS_SUCCESS;
  if (read) {
    // Whole rows, since the mapping may be of memory the processor reads uncached.
    const auto *base = static_cast<const uint8_t *>(mapped);
    size_t bytes = tenBits ? 2 : 1;
    for (uint32_t y = 0; y < visible.height; ++y) {
      std::memcpy(luma + y * lumaStride,
                  base + image.offsets[0] + (visible.y + y) * size_t{image.pitches[0]} +
                      visible.x * bytes,
                  visible.width * bytes);
    }
    for (uint32_t y = 0; y < (visible.height + 1u) / 2; ++y) {
      std::memcpy(chroma + y * chromaStride,
                  base + image.offsets[1] + (visible.y / 2 + y) * size_t{image.pitches[1]} +
                      visible.x / 2 * 2 * bytes,
                  (visible.width + 1u) / 2 * 2 * bytes);
    }
    vaUnmapBuffer(display, image.buf);
  }
  vaDestroyImage(display, image.image_id);
  return read;
}

// A picture's samples on its surface, which is held out of the decoder's pool while this is.
class SurfaceSamples : public SharedSamples {
public:
  SurfaceSamples(std::shared_ptr<Surface> surface, const VARectangle &visible, bool tenBits)
      : surface_(std::move(surface)), visible_(visible), tenBits_(tenBits) {}

  std::shared_ptr<const void> memory() const override { return surface_; }

  // The surface's memory, both planes in one layer and one layout, each plane in an object of its
  // own or both in one. The layout is whichever the GPU decodes into, which the compositor samples
  // or refuses: linear on AMD's, and Tile4 on Intel's, compressed where its driver compresses.
  // Mesa's driver gives a plane an object of its own whenever it cannot tell that two descriptors
  // stand for the same memory, which on DesktopOS it never can. Only for a picture at the surface's
  // top left corner, since an image of a plane must begin where the driver aligned it: an AMD GPU
  // takes an image's address in units of 256 bytes, and a tiled one begins on a tile.
  int exportMemory(SampleLayout &layout, std::string &why) const override {
    if (visible_.x != 0 || visible_.y != 0) {
      why = "the picture is not at its surface's top left corner";
      return -1;
    }
    VADRMPRIMESurfaceDescriptor described{};
    auto status = vaExportSurfaceHandle(
        surface_->display->get(), surface_->id, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_COMPOSED_LAYERS, &described);
    if (status != VA_STATUS_SUCCESS) {
      why = std::string("the driver could not export its surface: ") + vaErrorStr(status);
      return -1;
    }
    auto closeAll = [&described] {
      for (uint32_t index = 0; index < described.num_objects; ++index) {
        ::close(described.objects[index].fd);
      }
    };
    const auto &layer = described.layers[0];
    if (described.fourcc != (tenBits_ ? VA_FOURCC_P010 : VA_FOURCC_NV12) ||
        described.num_layers != 1 || layer.num_planes != 2) {
      why = "its surface is not one layer of two planes as its depth says";
      closeAll();
      return -1;
    }
    if (described.num_objects < 1 || described.num_objects > 2 || layer.object_index[0] != 0 ||
        layer.object_index[1] >= described.num_objects) {
      why = "its surface's planes are in " + std::to_string(described.num_objects) + " objects";
      closeAll();
      return -1;
    }
    layout.modifier = described.objects[0].drm_format_modifier;
    if (described.objects[layer.object_index[1]].drm_format_modifier != layout.modifier) {
      why = "its surface's planes are in different layouts";
      closeAll();
      return -1;
    }
    layout.stride = layer.pitch[0];
    layout.offset = layer.offset[0];
    layout.chromaStride = layer.pitch[1];
    layout.chromaOffset = layer.offset[1];
    layout.chromaMemory = layer.object_index[1] == 1 ? described.objects[1].fd : -1;
    if (described.num_objects == 2 && layer.object_index[1] == 0) {
      ::close(described.objects[1].fd);
    }
    return described.objects[0].fd;
  }

  bool copy(uint8_t *luma, size_t lumaStride, uint8_t *chroma, size_t chromaStride) const override {
    return copySurfaceSamples(surface_->display->get(), surface_->id, visible_, tenBits_, luma,
                              lumaStride, chroma, chromaStride);
  }

private:
  std::shared_ptr<Surface> surface_;
  VARectangle visible_;
  bool tenBits_;
};

// The color standard post-processing converts a picture's samples with, as draw.cpp chooses its
// matrix: BT.601 for its numbers and, unspecified, below 720 lines; BT.2020; and BT.709 otherwise.
VAProcColorStandardType standardFor(uint8_t matrix, uint32_t height) {
  if (matrix == 5 || matrix == 6 || (matrix == 2 && height < 720)) {
    return VAProcColorStandardBT601;
  }
  if (matrix == 9 || matrix == 10) {
    return VAProcColorStandardBT2020;
  }
  return VAProcColorStandardBT709;
}

// Draws decoded surfaces into pixels in memory: post-processing scales each to the size asked for
// and converts it to 32-bit BGRA in a surface of its own, which is read back.
class Drawer {
public:
  explicit Drawer(std::shared_ptr<Display> display)
      : owner_(std::move(display)), display_(owner_->get()) {}
  ~Drawer() {
    dropImage();
    target_.reset();
    if (context_ != VA_INVALID_ID) {
      vaDestroyContext(display_, context_);
    }
    if (config_ != VA_INVALID_ID) {
      vaDestroyConfig(display_, config_);
    }
  }
  Drawer(const Drawer &) = delete;
  Drawer &operator=(const Drawer &) = delete;

  // Whether the driver post-processes: the context draws are made with.
  bool open() {
    if (vaCreateConfig(display_, VAProfileNone, VAEntrypointVideoProc, nullptr, 0, &config_) !=
        VA_STATUS_SUCCESS) {
      config_ = VA_INVALID_ID;
      return false;
    }
    if (vaCreateContext(display_, config_, 0, 0, VA_PROGRESSIVE, nullptr, 0, &context_) !=
        VA_STATUS_SUCCESS) {
      context_ = VA_INVALID_ID;
      return false;
    }
    return true;
  }

  // Copies `visible`, the part of `source` the picture shows, as copySurfaceSamples() does.
  bool copySamples(VASurfaceID source, const VARectangle &visible, bool tenBits, uint8_t *luma,
                   size_t lumaStride, uint8_t *chroma, size_t chromaStride) {
    return copySurfaceSamples(display_, source, visible, tenBits, luma, lumaStride, chroma,
                              chromaStride);
  }

  // Draws `visible`, the part of `source` the picture shows, into `into` as media::draw() does.
  bool draw(VASurfaceID source, const VARectangle &visible, uint8_t matrix, bool fullRange,
            int rotation, uint32_t *into, uint32_t width, uint32_t height, size_t rowBytes) {
    // Scaled on the GPU to the size it is stored at, and turned as it is read back.
    auto turned = rotation == 90 || rotation == 270;
    auto storedWidth = turned ? height : width;
    auto storedHeight = turned ? width : height;
    if (!target(storedWidth, storedHeight) || !process(source, visible, matrix, fullRange)) {
      return false;
    }
    return readBack(rotation, into, width, height, rowBytes);
  }

private:
  // A BGRA surface of the size given, made again when the size changes.
  bool target(uint32_t width, uint32_t height) {
    if (target_ && width_ == width && height_ == height) {
      return true;
    }
    dropImage();
    target_.reset();
    VASurfaceAttrib format{};
    format.type = VASurfaceAttribPixelFormat;
    format.flags = VA_SURFACE_ATTRIB_SETTABLE;
    format.value.type = VAGenericValueTypeInteger;
    format.value.value.i = VA_FOURCC_BGRA;
    VASurfaceID id = VA_INVALID_ID;
    if (vaCreateSurfaces(display_, VA_RT_FORMAT_RGB32, width, height, &id, 1, &format, 1) !=
        VA_STATUS_SUCCESS) {
      return false;
    }
    target_ = std::make_unique<Surface>(owner_, id);
    width_ = width;
    height_ = height;
    return true;
  }

  // Colors come out in the primaries the picture has, as draw.cpp leaves them: naming the same
  // standard for both sides converts by the matrix and the range alone. Naming BT.709 for a BT.2020
  // picture would ask for its primaries to be converted, which Intel's driver refuses on a GPU
  // whose video enhancement engine cannot, as Wildcat Lake's.
  bool process(VASurfaceID source, const VARectangle &visible, uint8_t matrix, bool fullRange) {
    VARectangle output{0, 0, static_cast<uint16_t>(width_), static_cast<uint16_t>(height_)};
    VAProcPipelineParameterBuffer pipeline{};
    pipeline.surface = source;
    pipeline.surface_region = &visible;
    pipeline.surface_color_standard = standardFor(matrix, visible.height);
    pipeline.input_color_properties.color_range =
        fullRange ? VA_SOURCE_RANGE_FULL : VA_SOURCE_RANGE_REDUCED;
    pipeline.output_region = &output;
    pipeline.output_background_color = 0xff000000;
    pipeline.output_color_standard = pipeline.surface_color_standard;
    pipeline.output_color_properties.color_range = VA_SOURCE_RANGE_FULL;
    VABufferID buffer = VA_INVALID_ID;
    if (vaCreateBuffer(display_, context_, VAProcPipelineParameterBufferType, sizeof(pipeline), 1,
                       &pipeline, &buffer) != VA_STATUS_SUCCESS) {
      return false;
    }
    auto status = vaBeginPicture(display_, context_, target_->id);
    if (status == VA_STATUS_SUCCESS) {
      auto rendered = vaRenderPicture(display_, context_, &buffer, 1);
      auto ended = vaEndPicture(display_, context_);
      status = rendered == VA_STATUS_SUCCESS ? ended : rendered;
    }
    vaDestroyBuffer(display_, buffer);
    // The driver orders the decode before post-processing; this waits for both.
    if (status == VA_STATUS_SUCCESS) {
      status = vaSyncSurface(display_, target_->id);
    }
    if (status != VA_STATUS_SUCCESS && !warned_) {
      warned_ = true;
      base::logWarning("The GPU could not convert a %ux%u picture of color standard %d: %s.",
                       visible.width, visible.height,
                       static_cast<int>(pipeline.surface_color_standard), vaErrorStr(status));
    }
    return status == VA_STATUS_SUCCESS;
  }

  // Copies the target into `into`, turned. The surface is read directly where the driver can
  // derive an image of it, and copied into an image of this drawer's first otherwise.
  bool readBack(int rotation, uint32_t *into, uint32_t width, uint32_t height, size_t rowBytes) {
    VAImage image{};
    auto derived = vaDeriveImage(display_, target_->id, &image) == VA_STATUS_SUCCESS;
    if (!derived) {
      if (image_.image_id == VA_INVALID_ID) {
        VAImageFormat format{.fourcc = VA_FOURCC_BGRA,
                             .byte_order = VA_LSB_FIRST,
                             .bits_per_pixel = 32,
                             .depth = 32,
                             .red_mask = 0x00ff0000,
                             .green_mask = 0x0000ff00,
                             .blue_mask = 0x000000ff,
                             .alpha_mask = 0xff000000};
        if (vaCreateImage(display_, &format, static_cast<int>(width_), static_cast<int>(height_),
                          &image_) != VA_STATUS_SUCCESS) {
          image_.image_id = VA_INVALID_ID;
          return false;
        }
      }
      if (vaGetImage(display_, target_->id, 0, 0, width_, height_, image_.image_id) !=
          VA_STATUS_SUCCESS) {
        return false;
      }
      image = image_;
    }
    void *mapped = nullptr;
    auto read = vaMapBuffer(display_, image.buf, &mapped) == VA_STATUS_SUCCESS;
    if (read) {
      // Red and blue the other way around in an image the driver chose.
      auto swap = image.format.fourcc == VA_FOURCC_RGBA || image.format.fourcc == VA_FOURCC_RGBX;
      const auto *base = static_cast<const uint8_t *>(mapped) + image.offsets[0];
      auto pitch = image.pitches[0];
      // Upright, whole rows are copied, since the mapping may be of memory the processor reads
      // uncached, where a read a pixel at a time is many times slower; the pixels are then made
      // right in the copy.
      if (rotation == 0) {
        for (uint32_t y = 0; y < height; ++y) {
          auto *row =
              reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(into) + y * rowBytes);
          std::memcpy(row, base + y * pitch, width * 4);
          for (uint32_t x = 0; x < width; ++x) {
            auto pixel = row[x];
            if (swap) {
              pixel = (pixel & 0x0000ff00) | ((pixel & 0xff) << 16) | ((pixel >> 16) & 0xff);
            }
            row[x] = pixel | 0xff000000u;
          }
        }
      }
      for (uint32_t y = 0; rotation != 0 && y < height; ++y) {
        auto *row = reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(into) + y * rowBytes);
        for (uint32_t x = 0; x < width; ++x) {
          // Where this pixel of the upright picture is in the stored one, as draw.cpp turns it.
          uint32_t sx = x, sy = y;
          if (rotation == 90) {
            sx = y, sy = height_ - 1 - x;
          } else if (rotation == 180) {
            sx = width_ - 1 - x, sy = height_ - 1 - y;
          } else if (rotation == 270) {
            sx = width_ - 1 - y, sy = x;
          }
          uint32_t pixel;
          std::memcpy(&pixel, base + sy * pitch + sx * 4, 4);
          if (swap) {
            pixel = (pixel & 0x0000ff00) | ((pixel & 0xff) << 16) | ((pixel >> 16) & 0xff);
          }
          row[x] = pixel | 0xff000000u;
        }
      }
      vaUnmapBuffer(display_, image.buf);
    }
    if (derived) {
      vaDestroyImage(display_, image.image_id);
    }
    return read;
  }

  void dropImage() {
    if (image_.image_id != VA_INVALID_ID) {
      vaDestroyImage(display_, image_.image_id);
      image_.image_id = VA_INVALID_ID;
    }
  }

  std::shared_ptr<Display> owner_;
  VADisplay display_;
  VAConfigID config_ = VA_INVALID_ID;
  VAContextID context_ = VA_INVALID_ID;
  std::unique_ptr<Surface> target_;
  uint32_t width_ = 0, height_ = 0;
  VAImage image_{.image_id = VA_INVALID_ID};
  // Whether a conversion that failed has been logged, which later ones would only repeat.
  bool warned_ = false;
};

// A picture the decoder gave, on its surface.
class Output : public Frame {
public:
  Output(Drawer &drawer, std::shared_ptr<Surface> surface, const VARectangle &visible,
         const Color &color, bool tenBits)
      : drawer_(drawer), surface_(std::move(surface)), visible_(visible), color_(color),
        tenBits_(tenBits) {}

  bool draw(int rotation, uint32_t *into, uint32_t width, uint32_t height,
            size_t rowBytes) const override {
    return drawer_.draw(surface_->id, visible_, color_.matrix, color_.fullRange, rotation, into,
                        width, height, rowBytes);
  }

  bool copySamples(uint8_t *luma, size_t lumaStride, uint8_t *chroma,
                   size_t chromaStride) const override {
    return drawer_.copySamples(surface_->id, visible_, tenBits_, luma, lumaStride, chroma,
                               chromaStride);
  }

  // Once decoding it has finished, since what shares it reads it without waiting.
  std::shared_ptr<const SharedSamples> share() const override {
    if (vaSyncSurface(surface_->display->get(), surface_->id) != VA_STATUS_SUCCESS) {
      return nullptr;
    }
    return std::make_shared<SurfaceSamples>(surface_, visible_, tenBits_);
  }

  Time pts = 0;
  uint32_t width() const { return visible_.width; }
  uint32_t height() const { return visible_.height; }
  const Color &color() const { return color_; }

private:
  Drawer &drawer_;
  std::shared_ptr<Surface> surface_;
  VARectangle visible_;
  Color color_;
  bool tenBits_;
};

// The VA-API profile a stream's profile decodes with, or VAProfileNone for one the system does not
// decode on the GPU.
VAProfile profileFor(::media::VideoCodecProfile profile) {
  switch (profile) {
  case ::media::H264PROFILE_BASELINE:
    return VAProfileH264ConstrainedBaseline;
  case ::media::H264PROFILE_MAIN:
    return VAProfileH264Main;
  case ::media::H264PROFILE_HIGH:
    return VAProfileH264High;
  case ::media::HEVCPROFILE_MAIN:
    return VAProfileHEVCMain;
  case ::media::HEVCPROFILE_MAIN10:
    return VAProfileHEVCMain10;
  case ::media::VP9PROFILE_PROFILE0:
    return VAProfileVP9Profile0;
  case ::media::VP9PROFILE_PROFILE2:
    return VAProfileVP9Profile2;
  // 8 and 10 bits alike.
  case ::media::AV1PROFILE_PROFILE_MAIN:
    return VAProfileAV1Profile0;
  default:
    return VAProfileNone;
  }
}

// The first profile of `codec` the system decodes on the GPU, or VAProfileNone for a codec it
// decodes on the processor alone.
VAProfile firstProfile(Codec codec) {
  switch (codec) {
  case Codec::kH264:
    return VAProfileH264Main;
  case Codec::kHevc:
    return VAProfileHEVCMain;
  case Codec::kVp9:
    return VAProfileVP9Profile0;
  case Codec::kAv1:
    return VAProfileAV1Profile0;
  default:
    return VAProfileNone;
  }
}

class Hardware : public VideoDecoder, public ::media::VaapiDecodeSurfaceHandler {
public:
  Hardware(std::shared_ptr<Display> display, const Track &track)
      : display_(std::move(display)), drawer_(display_), codec_(track.codec), color_(track.color) {}

  ~Hardware() override {
    // The decoder holds pictures on surfaces of the pool, which goes after it.
    decoder_.reset();
  }

  bool open(const Track &track) {
    if (!drawer_.open()) {
      return false;
    }
    if (codec_ == Codec::kH264 && !track.config.empty() &&
        !avcParameters(track.config, header_, lengthSize_)) {
      return false;
    }
    if (codec_ == Codec::kHevc && !track.config.empty() &&
        !hevcParameters(track.config, header_, lengthSize_)) {
      return false;
    }
    // A wrapper for the codec's first profile, which the stream's own replaces as decoding starts,
    // since the delegates are made with one. A GPU that does not decode the codec has none.
    wrapper_ = ::media::VaapiWrapper::Create(display_->get(), firstProfile(codec_));
    if (!wrapper_) {
      return false;
    }
    if (codec_ == Codec::kH264) {
      auto delegate = std::make_unique<::media::H264VaapiVideoDecoderDelegate>(this, wrapper_);
      delegate_ = delegate.get();
      decoder_ = std::make_unique<::media::H264Decoder>(std::move(delegate),
                                                        ::media::VIDEO_CODEC_PROFILE_UNKNOWN);
    } else if (codec_ == Codec::kHevc) {
      auto delegate = std::make_unique<::media::H265VaapiVideoDecoderDelegate>(
          this, wrapper_, ::base::DoNothing(), nullptr, ::media::EncryptionScheme::kUnencrypted);
      delegate_ = delegate.get();
      decoder_ = std::make_unique<::media::H265Decoder>(std::move(delegate),
                                                        ::media::VIDEO_CODEC_PROFILE_UNKNOWN);
    } else if (codec_ == Codec::kVp9) {
      auto delegate = std::make_unique<::media::VP9VaapiVideoDecoderDelegate>(this, wrapper_);
      delegate_ = delegate.get();
      decoder_ = std::make_unique<::media::VP9Decoder>(std::move(delegate),
                                                       ::media::VIDEO_CODEC_PROFILE_UNKNOWN);
    } else {
      auto delegate = std::make_unique<::media::AV1VaapiVideoDecoderDelegate>(this, wrapper_);
      delegate_ = delegate.get();
      decoder_ = std::make_unique<::media::AV1Decoder>(std::move(delegate),
                                                       ::media::VIDEO_CODEC_PROFILE_UNKNOWN);
    }
    sendHeader_ = !header_.empty();
    return true;
  }

  bool send(const Packet &packet) override {
    given_.reset();
    if (!decoder_ || packet.data.empty()) {
      return false;
    }
    // The stream it was given is not all decoded, and would be lost.
    if (waiting_ && (!run() || waiting_)) {
      return false;
    }
    auto stream = lengthSize_ ? startCodes(packet.data, lengthSize_) : packet.data;
    if (sendHeader_) {
      stream.insert(stream.begin(), header_.begin(), header_.end());
      sendHeader_ = false;
    }
    if (stream.empty()) {
      return false;
    }
    auto id = next_++;
    stamps_[static_cast<size_t>(id) % kStamps] = packet.pts;
    auto buffer = ::base::MakeRefCounted<::media::DecoderBuffer>(std::move(stream));
    buffer->set_timestamp(::base::Microseconds(packet.pts));
    buffer->set_is_key_frame(packet.key);
    decoder_->SetStream(id, std::move(buffer));
    return run();
  }

  bool receive(Picture &picture) override {
    given_.reset();
    // Decoding that stopped for want of surfaces goes on, now that pictures have been taken, and
    // a drain asked for meanwhile follows it.
    if (outputs_.empty() && waiting_ && !run()) {
      return false;
    }
    if (outputs_.empty() && draining_ && !waiting_) {
      draining_ = false;
      (void)decoder_->Flush();
    }
    if (outputs_.empty()) {
      return false;
    }
    given_ = std::move(outputs_.front());
    outputs_.pop_front();
    picture = Picture();
    picture.pts = given_->pts;
    picture.width = given_->width();
    picture.height = given_->height();
    picture.depth = depth_;
    picture.chroma = Picture::Chroma::kHalf420;
    picture.color = given_->color();
    picture.frame = given_.get();
    return true;
  }

  void drain() override {
    if (!decoder_) {
      return;
    }
    if (waiting_) {
      draining_ = true;
      return;
    }
    (void)decoder_->Flush();
  }

  void reset() override {
    given_.reset();
    outputs_.clear();
    waiting_ = draining_ = false;
    if (decoder_) {
      decoder_->Reset();
    }
    sendHeader_ = !header_.empty();
  }

  bool full() const override { return waiting_; }

  // ---- ::media::VaapiDecodeSurfaceHandler ----

  // A surface of the pool no picture holds, or a new one while the pool is smaller than the
  // decoder's references and kOutside; null when there is neither, which has the decoder stop
  // until pictures are taken. Each is made to be exported, as one shared is (SurfaceSamples), so
  // the driver never moves it to other memory to export it.
  std::unique_ptr<::media::VASurfaceHandle> CreateSurface() override {
    std::shared_ptr<Surface> free;
    for (auto &surface : pool_) {
      if (surface.use_count() == 1) {
        free = surface;
        break;
      }
    }
    if (!free && pool_.size() < most_) {
      VASurfaceID id = VA_INVALID_ID;
      VASurfaceAttrib exported{.type = VASurfaceAttribMemoryType,
                               .flags = VA_SURFACE_ATTRIB_SETTABLE,
                               .value = {.type = VAGenericValueTypeInteger,
                                         .value = {.i = VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2}}};
      if (vaCreateSurfaces(display_->get(), format_, static_cast<unsigned>(size_.width()),
                           static_cast<unsigned>(size_.height()), &id, 1, &exported,
                           1) == VA_STATUS_SUCCESS) {
        free = std::make_shared<Surface>(display_, id);
        pool_.push_back(free);
      }
    }
    if (!free) {
      return nullptr;
    }
    auto id = free->id;
    return std::make_unique<::media::VASurfaceHandle>(id, [held = std::move(free)](VASurfaceID) {});
  }

  void SurfaceReady(VASurfaceID id, int32_t bitstream, const ::gfx::Rect &visible,
                    const ::media::VideoColorSpace &colors,
                    const ::gfx::HDRMetadata &metadata) override {
    auto found =
        std::ranges::find_if(pool_, [id](const auto &surface) { return surface->id == id; });
    if (found == pool_.end()) {
      return;
    }
    // The stream's own colors, and the container's where the stream does not say.
    // Chromium numbers each part as the standard does, with one more for what is not valid.
    auto said = [](auto part) {
      using Part = decltype(part);
      return part == Part::INVALID ? Color::kUnsaid : static_cast<uint8_t>(part);
    };
    Color color{said(colors.primaries()), said(colors.transfer()), said(colors.matrix()), false,
                Color::peakOf(metadata.cta_861_3 ? metadata.cta_861_3->fMaxCLL : 0,
                              metadata.smpte_st_2086
                                  ? metadata.smpte_st_2086->fMaximumDisplayMasteringLuminance
                                  : 0)};
    color = color.over(color_);
    color.fullRange = colors.range() == ::gfx::ColorSpace::RangeID::FULL ||
                      (colors.range() != ::gfx::ColorSpace::RangeID::LIMITED && color_.fullRange);
    VARectangle region{static_cast<int16_t>(visible.x()), static_cast<int16_t>(visible.y()),
                       static_cast<uint16_t>(visible.width()),
                       static_cast<uint16_t>(visible.height())};
    auto output = std::make_unique<Output>(drawer_, *found, region, color, depth_ > 8);
    output->pts = stamps_[static_cast<size_t>(bitstream) % kStamps];
    outputs_.push_back(std::move(output));
  }

private:
  // Decodes what the decoder was given, until it needs more or runs out of surfaces; false when the
  // stream could not be decoded, which leaves the decoder to begin again at the next key picture.
  bool run() {
    waiting_ = false;
    for (;;) {
      switch (decoder_->Decode()) {
      case ::media::AcceleratedVideoDecoder::kRanOutOfStreamData:
        return true;
      case ::media::AcceleratedVideoDecoder::kConfigChange:
        if (!configure()) {
          failed();
          return false;
        }
        continue;
      case ::media::AcceleratedVideoDecoder::kRanOutOfSurfaces:
        // Every surface held, none by pictures waiting to be taken: the pool is too small.
        if (outputs_.empty() && !given_) {
          failed();
          return false;
        }
        waiting_ = true;
        return true;
      default:
        failed();
        return false;
      }
    }
  }

  void failed() {
    decoder_->Reset();
    waiting_ = draining_ = false;
    sendHeader_ = !header_.empty();
  }

  // Makes a decode context for the stream's profile, size and depth, which the decoder has just
  // read; false for one the GPU does not decode.
  bool configure() {
    auto profile = profileFor(decoder_->GetProfile());
    auto depth = decoder_->GetBitDepth();
    if (profile == VAProfileNone ||
        decoder_->GetChromaSampling() != ::media::VideoChromaSampling::k420 ||
        (depth != 8 && depth != 10)) {
      return false;
    }
    delegate_->OnVAContextDestructionSoon();
    auto wrapper = ::media::VaapiWrapper::Create(display_->get(), profile);
    if (!wrapper || !wrapper->CreateContext(decoder_->GetPicSize(), {})) {
      return false;
    }
    wrapper_ = std::move(wrapper);
    delegate_->set_vaapi_wrapper(wrapper_);
    // Pictures given out keep the old surfaces until they are let go.
    pool_.clear();
    size_ = decoder_->GetPicSize();
    format_ = depth == 8 ? VA_RT_FORMAT_YUV420 : VA_RT_FORMAT_YUV420_10;
    depth_ = depth;
    most_ = decoder_->GetRequiredNumOfPictures() + kOutside;
    return true;
  }

  std::shared_ptr<Display> display_;
  Drawer drawer_;
  Codec codec_;
  Color color_;

  std::vector<uint8_t> header_;
  int lengthSize_ = 0;
  bool sendHeader_ = false;

  scoped_refptr<::media::VaapiWrapper> wrapper_;
  ::media::VaapiVideoDecoderDelegate *delegate_ = nullptr;
  std::vector<std::shared_ptr<Surface>> pool_;
  ::gfx::Size size_;
  unsigned format_ = VA_RT_FORMAT_YUV420;
  uint8_t depth_ = 8;
  size_t most_ = 0;
  std::deque<std::unique_ptr<Output>> outputs_;
  std::unique_ptr<Output> given_;
  std::unique_ptr<::media::AcceleratedVideoDecoder> decoder_;
  // Decoding stopped for want of surfaces, and a drain asked for while it was.
  bool waiting_ = false, draining_ = false;

  int32_t next_ = 0;
  Time stamps_[kStamps] = {};
};
} // namespace

std::unique_ptr<VideoDecoder> openHardwareVideo(const Track &track) {
  if (!track.video || firstProfile(track.codec) == VAProfileNone) {
    return nullptr;
  }
  auto display = Display::open();
  if (!display) {
    return nullptr;
  }
  auto decoder = std::make_unique<Hardware>(std::move(display), track);
  return decoder->open(track) ? std::move(decoder) : nullptr;
}
} // namespace desktop::media
