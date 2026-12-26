/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   graphitepresent
 *   Desktop Graphics Utilities
 **********************************************************/
#include <algorithm>
#include <amdgpu/protocol.h>
#include <atomic>
#include <base/process.h>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <display/color.h>
#include <drawing/vulkan.h>
#include <gpu/native.h>
#include <mutex>
#include <stdio.h>
#include <thread>
#include <vector>

#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkGradient.h"
#include "include/gpu/graphite/Image.h"
#include "include/gpu/graphite/Recording.h"
#include "include/gpu/graphite/Surface.h"

// Takes the screen through drawing::VulkanDisplay and draws a frame shaped like the compositor's
// with Skia Graphite for each of 240 frames: a full-screen gradient, and three moving windows, each
// a shadow, a frame and a title bar around the same GPU-resident image of window contents, scaled.
// It reports how long each part of a frame took, to size a compositor that draws on the GPU. Then,
// where the device can time its work, it draws each part of the frame on its own for 60 frames, to
// say how the GPU's time divides among them, with the graphics and memory clocks the AMD GPU driver
// reports while each runs; and draws the whole frame and a clear into a surface Graphite allocates
// itself rather than the linear scanout image, to compare.
//
// Between the two it draws white in a space whose one is brighter than white, as an output lit in
// HDR composes in, on every swapchain image, then in sRGB again, and checks what each came to.
//
// Exits 0 when every frame was presented, 2 when there is no display to present to, and 1 on any
// failure. See ports/mesa/README.md, Presenting.
namespace {
using Clock = std::chrono::steady_clock;

constexpr int kNoDisplay = 2;
constexpr int kFrames = 240;
constexpr int kPartFrames = 60;

// The parts of a frame. A frame without the gradient is cleared instead.
enum Part : unsigned {
  kGradient = 1,
  kShadows = 2,
  kBorders = 4,
  kTitles = 8,
  kContents = 16,
  kWhole = kGradient | kShadows | kBorders | kTitles | kContents,
};

// Window contents: what a client would have drawn, made once on the CPU and uploaded.
constexpr int kContentWidth = 800;
constexpr int kContentHeight = 600;
constexpr float kTitleHeight = 28;

sk_sp<SkImage> makeContents() {
  auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(kContentWidth, kContentHeight));
  auto *canvas = surface->getCanvas();
  canvas->clear(SK_ColorWHITE);

  SkPaint paint;
  paint.setAntiAlias(true);
  for (int row = 0; row < 12; ++row) {
    paint.setColor(row % 2 ? SkColorSetRGB(0xe8, 0xec, 0xf4) : SK_ColorWHITE);
    canvas->drawRect(SkRect::MakeXYWH(0, row * 50.0f, kContentWidth, 50), paint);
    paint.setColor(SkColorSetRGB(0x30, 0x50, 0x90));
    canvas->drawRect(SkRect::MakeXYWH(20, row * 50.0f + 18, 200 + (row * 37) % 300, 14), paint);
  }
  paint.setColor(SkColorSetRGB(0xd0, 0x40, 0x30));
  canvas->drawCircle(640, 150, 90, paint);
  return surface->makeImageSnapshot();
}

// One frame of the given parts: `frame` moves the windows along their paths.
void drawFrame(SkCanvas &canvas, SkISize size, const SkImage &contents, int frame, unsigned parts) {
  if (!(parts & kGradient)) {
    canvas.clear(SkColorSetRGB(0x10, 0x20, 0x30));
  }
  SkPoint ends[2] = {{0, 0}, {0, static_cast<float>(size.height())}};
  SkColor4f colors[2] = {SkColor4f::FromColor(SkColorSetRGB(0x20, 0x50, 0x80)),
                         SkColor4f::FromColor(SkColorSetRGB(0x10, 0x20, 0x30))};
  SkPaint background;
  background.setShader(SkShaders::LinearGradient(
      ends, SkGradient(SkGradient::Colors(SkSpan(colors), SkTileMode::kClamp), {})));
  if (parts & kGradient) {
    canvas.drawPaint(background);
  }

  SkPaint shadow;
  shadow.setAntiAlias(true);
  shadow.setColor(SkColorSetARGB(0x60, 0, 0, 0));
  SkPaint border;
  border.setAntiAlias(true);
  border.setColor(SkColorSetRGB(0xc0, 0xc4, 0xcc));
  SkPaint title;
  title.setColor(SkColorSetRGB(0x0a, 0x24, 0x6a));

  // Three windows at scales the compositor draws clients at: 1, 1.25 and 0.75.
  const float scales[] = {1.0f, 1.25f, 0.75f};
  for (int window = 0; window < 3; ++window) {
    auto phase = frame * 0.02f + window * 2.1f;
    auto width = kContentWidth * scales[window];
    auto height = kContentHeight * scales[window];
    auto left = (size.width() - width) * (0.5f + 0.45f * std::sin(phase));
    auto top = (size.height() - height - kTitleHeight) * (0.5f + 0.45f * std::cos(phase * 1.3f));
    auto outer =
        SkRect::MakeXYWH(left - 4, top - kTitleHeight - 4, width + 8, height + kTitleHeight + 8);

    if (parts & kShadows) {
      canvas.drawRRect(SkRRect::MakeRectXY(outer.makeOffset(8, 8), 6, 6), shadow);
    }
    if (parts & kBorders) {
      canvas.drawRRect(SkRRect::MakeRectXY(outer, 6, 6), border);
    }
    if (parts & kTitles) {
      canvas.drawRect(SkRect::MakeXYWH(left, top - kTitleHeight, width, kTitleHeight), title);
    }
    if (parts & kContents) {
      canvas.drawImageRect(&contents, SkRect::MakeXYWH(left, top, width, height),
                           SkSamplingOptions(SkFilterMode::kLinear), nullptr);
    }
  }
}

// The AMD GPU's graphics and data fabric clocks in MHz, read with amdgpu's sensor query through a
// native context of its own every 2 ms on a thread, while a part of the frame is presented.
class ClockSampler {
public:
  // Null where there is no AMD GPU, or its driver does not answer the query.
  static std::unique_ptr<ClockSampler> open() {
    std::unique_ptr<ClockSampler> sampler(new ClockSampler);
    sampler->gpu_ = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE);
    if (!sampler->gpu_) {
      return nullptr;
    }
    desktop_gpu_capabilities capabilities{};
    desktop_gpu_get_capabilities(sampler->gpu_, &capabilities);
    sampler->context_ =
        desktop_gpu_context_create(sampler->gpu_, "graphitepresent", capabilities.max_timelines);
    if (!sampler->context_) {
      return nullptr;
    }
    sampler->responses_ = desktop_gpu_resource_create(sampler->context_, VIRTGPU_BLOB_MEM_HOST3D,
                                                      VIRTGPU_BLOB_FLAG_USE_MAPPABLE, 0, kSize);
    size_t size = 0;
    sampler->shared_ = sampler->responses_ ? static_cast<amdvgpu_shmem *>(desktop_gpu_resource_map(
                                                 sampler->responses_, nullptr, &size))
                                           : nullptr;
    if (!sampler->shared_ || (size != kSize) || !sampler->read(AMDGPU_INFO_SENSOR_GFX_SCLK)) {
      return nullptr;
    }
    return sampler;
  }

  ~ClockSampler() {
    stop();
    if (responses_) {
      desktop_gpu_resource_destroy(responses_);
    }
    if (context_) {
      desktop_gpu_context_destroy(context_);
    }
    if (gpu_) {
      desktop_gpu_close(gpu_);
    }
  }

  // An AMDGPU_INFO_SENSOR_* clock in MHz, or zero if it could not be read.
  uint32_t read(uint32_t sensor) {
    amdgpu_ccmd_query_info_req request{};
    request.hdr.cmd = AMDGPU_CCMD_QUERY_INFO;
    request.hdr.len = sizeof(request);
    request.hdr.seqno = ++seqno_;
    request.hdr.rsp_off = 0;
    request.info.query = AMDGPU_INFO_SENSOR;
    request.info.return_size = sizeof(uint32_t);
    request.info.sensor_info.type = sensor;

    auto *memory = reinterpret_cast<uint8_t *>(shared_) + shared_->base.rsp_mem_offset;
    constexpr uint32_t kAnswer = (sizeof(amdgpu_ccmd_query_info_rsp) + sizeof(uint32_t) + 7) & ~7u;
    memset(memory, 0, kAnswer);
    reinterpret_cast<vdrm_ccmd_rsp *>(memory)->len = kAnswer;
    uint64_t completion = 0;
    if (desktop_gpu_submit(context_, &request, sizeof(request), 0, nullptr, 0, &completion) ||
        (__atomic_load_n(&shared_->base.seqno, __ATOMIC_ACQUIRE) != seqno_)) {
      return 0;
    }
    const auto *answer = reinterpret_cast<const amdgpu_ccmd_query_info_rsp *>(memory);
    uint32_t value = 0;
    if (!answer->hdr.ret) {
      memcpy(&value, answer->payload, sizeof(value));
    }
    return value;
  }

  void start() {
    graphics_.clear();
    fabric_.clear();
    running_ = true;
    thread_ = std::thread([this] {
      while (running_) {
        auto graphics = read(AMDGPU_INFO_SENSOR_GFX_SCLK);
        auto fabric = read(AMDGPU_INFO_SENSOR_GFX_MCLK);
        {
          std::lock_guard lock(mutex_);
          graphics_.push_back(graphics);
          fabric_.push_back(fabric);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
    });
  }

  void stop() {
    running_ = false;
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  // What start() to stop() read, sorted.
  std::vector<long long> graphics() { return sorted(graphics_); }
  std::vector<long long> fabric() { return sorted(fabric_); }

private:
  static constexpr uint64_t kSize = 4096;

  ClockSampler() = default;

  std::vector<long long> sorted(const std::vector<uint32_t> &samples) {
    std::lock_guard lock(mutex_);
    std::vector<long long> result(samples.begin(), samples.end());
    std::sort(result.begin(), result.end());
    return result;
  }

  desktop_gpu *gpu_ = nullptr;
  desktop_gpu_context *context_ = nullptr;
  desktop_gpu_resource *responses_ = nullptr;
  amdvgpu_shmem *shared_ = nullptr;
  uint32_t seqno_ = 0;
  std::thread thread_;
  std::atomic<bool> running_ = false;
  std::mutex mutex_;
  std::vector<uint32_t> graphics_, fabric_;
};

// Microseconds, sorted in place, as "min / median / max".
void report(const char *what, std::vector<long long> &samples) {
  if (samples.empty()) {
    return;
  }
  std::sort(samples.begin(), samples.end());
  printf("  %s: %lld / %lld / %lld us\n", what, samples.front(), samples[samples.size() / 2],
         samples.back());
}

long long since(Clock::time_point from) {
  return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - from).count();
}
// Per frame after the first: waiting for an image, which is where a program ahead of the display
// waits for the flip; recording the drawing; and presenting, which runs the drawing and queues the
// image; the time from one present's return to the next; and, where the device can time it, how
// long the drawing took on the GPU. The first frame may compile pipelines, so it is kept apart.
struct Run {
  std::vector<long long> acquiring, recording, presenting, intervals, drawing;
  long long first = 0;
  long long firstDrawn = -1;
  long long milliseconds = 0;
};

// Presents `frames` frames of `parts`. False, having said why, if one could not be presented.
bool present(desktop::drawing::VulkanDisplay &display, const SkImage &contents, unsigned parts,
             int frames, Run &run) {
  auto size = display.size();
  auto finished = display.finishedFrames().count;
  auto last = Clock::now();
  auto begun = last;
  for (int frame = 0; frame < frames; ++frame) {
    auto at = Clock::now();
    auto *surface = display.acquire();
    if (!surface) {
      fprintf(stderr, "graphitepresent: acquiring frame %d failed\n", frame);
      return false;
    }
    auto acquired = since(at);

    at = Clock::now();
    drawFrame(*surface->getCanvas(), size, contents, frame, parts);
    auto recorded = since(at);

    at = Clock::now();
    if (!display.present()) {
      fprintf(stderr, "graphitepresent: presenting frame %d failed\n", frame);
      return false;
    }
    auto presented = since(at);

    auto now = Clock::now();
    auto interval = std::chrono::duration_cast<std::chrono::microseconds>(now - last).count();
    last = now;

    // Only a frame whose finish present() has already seen is timed. Any other is skipped, since
    // the time reported would be an earlier frame's.
    long long drawn = -1;
    if (display.timesFrames()) {
      auto finishes = display.finishedFrames();
      if (finishes.count == finished + 1) {
        drawn = static_cast<long long>(finishes.lastGpuNanoseconds / 1000);
      }
      finished = finishes.count;
    }

    if (!frame) {
      run.first = acquired + recorded + presented;
      run.firstDrawn = drawn;
      continue;
    }
    if (drawn >= 0) {
      run.drawing.push_back(drawn);
    }
    run.acquiring.push_back(acquired);
    run.recording.push_back(recorded);
    run.presenting.push_back(presented);
    run.intervals.push_back(interval);
  }
  run.milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(last - begun).count();
  return true;
}
// Draws `frames` frames of `parts` into a surface of `size` that Graphite allocates, tiled as it
// chooses, submitting and waiting for each. The GPU time in microseconds of each frame after the
// first, which uploads the window contents; empty if the surface could not be drawn or timed.
std::vector<long long> drawOffscreen(desktop::drawing::VulkanContext &context, SkISize size,
                                     unsigned parts, int frames) {
  auto &graphite = context.graphite();
  auto recorder = graphite.makeRecorder();
  auto contents =
      SkImages::TextureFromImage(recorder.get(), makeContents().get(), {.fMipmapped = false});
  auto surface = SkSurfaces::RenderTarget(
      recorder.get(), SkImageInfo::Make(size, kBGRA_8888_SkColorType, kPremul_SkAlphaType));
  if (!contents || !surface) {
    return {};
  }

  std::vector<long long> times;
  for (int frame = 0; frame < frames; ++frame) {
    drawFrame(*surface->getCanvas(), size, *contents, frame, parts);
    auto recording = recorder->snap();
    long long elapsed = -1;
    skgpu::graphite::InsertRecordingInfo info;
    info.fRecording = recording.get();
    info.fGpuStatsFlags = skgpu::GpuStatsFlags::kElapsedTime;
    info.fFinishedContext = &elapsed;
    info.fFinishedWithStatsProc = [](skgpu::graphite::GpuFinishedContext context,
                                     skgpu::CallbackResult result, const skgpu::GpuStats &stats) {
      if (result == skgpu::CallbackResult::kSuccess) {
        *static_cast<long long *>(context) = static_cast<long long>(stats.elapsedTime / 1000);
      }
    };
    if (!graphite.insertRecording(info)) {
      return {};
    }
    graphite.submit(skgpu::graphite::SyncToCpu::kYes);
    if (frame && (elapsed >= 0)) {
      times.push_back(elapsed);
    }
  }
  return times;
}

// Draws white on each of the display's images in sRGB's curve carried on to four times white, and
// then in sRGB, and checks the values it comes to.
bool changeSpaces(desktop::drawing::VulkanContext &context,
                  desktop::drawing::VulkanDisplay &display) {
  constexpr double kHeadroom = 4;
  auto scale = desktop::display::color::headroomScale(kHeadroom);
  auto curve = SkNamedTransferFn::kSRGB;
  curve.a *= static_cast<float>(scale);
  curve.c *= static_cast<float>(scale);
  curve.d /= static_cast<float>(scale);
  std::vector<uint32_t> pixels(static_cast<size_t>(display.size().area()));
  for (auto headroom : {true, false}) {
    auto space = headroom ? SkColorSpace::MakeRGB(curve, SkNamedGamut::kSRGB) : nullptr;
    if (!display.setSpace(space)) {
      fprintf(stderr, "graphitepresent: the display did not take another color space\n");
      return false;
    }
    auto expected = headroom ? static_cast<int>(std::lround(255 / scale)) : 255;
    for (uint32_t image = 0; image < display.imageCount(); ++image) {
      auto *surface = display.acquire();
      if (!surface) {
        fprintf(stderr, "graphitepresent: no image could be acquired in another color space\n");
        return false;
      }
      if (display.setSpace(nullptr)) {
        fprintf(stderr, "graphitepresent: the color space changed under an acquired image\n");
        return false;
      }
      surface->getCanvas()->clear(SK_ColorWHITE);
      SkPixmap into(SkImageInfo::Make(display.size(), kBGRA_8888_SkColorType, kPremul_SkAlphaType,
                                      display.space()),
                    pixels.data(), static_cast<size_t>(display.size().width()) * 4);
      auto read = context.readPixels(display.recorder(), *surface, into);
      if (!display.present() || !read) {
        fprintf(stderr, "graphitepresent: a frame in another color space failed\n");
        return false;
      }
      auto white = static_cast<int>(pixels[pixels.size() / 2] & 0xff);
      if (std::abs(white - expected) > 1) {
        fprintf(stderr, "graphitepresent: white came to %d rather than %d\n", white, expected);
        return false;
      }
    }
  }
  return true;
}

// A sampler's clocks since start(), as "min / median / max" of each.
void reportClocks(ClockSampler *sampler) {
  if (!sampler) {
    return;
  }
  sampler->stop();
  auto graphics = sampler->graphics();
  auto fabric = sampler->fabric();
  if (graphics.empty()) {
    return;
  }
  printf(
      "    %zu clock samples, MHz: graphics %lld / %lld / %lld, data fabric %lld / %lld / %lld\n",
      graphics.size(), graphics.front(), graphics[graphics.size() / 2], graphics.back(),
      fabric.front(), fabric[fabric.size() / 2], fabric.back());
}
} // namespace

int main(int, char *[], char *[]) {
  auto started = Clock::now();
  std::string why;
  auto context =
      desktop::drawing::VulkanContext::create(why, desktop::drawing::VulkanContext::Use::kDisplay);
  if (!context) {
    printf("No Vulkan display: %s.\n", why.c_str());
    return kNoDisplay;
  }

  auto display = desktop::drawing::VulkanDisplay::open(*context, {}, why);
  if (!display) {
    printf("No Vulkan display: %s.\n", why.c_str());
    return kNoDisplay;
  }
  auto size = display->size();
  printf("Display %dx%d on %s, %u images, opened in %lld ms.\n", size.width(), size.height(),
         context->deviceName().c_str(), display->imageCount(), since(started) / 1000);

  auto contents =
      SkImages::TextureFromImage(&display->recorder(), makeContents().get(), {.fMipmapped = false});
  if (!contents) {
    fprintf(stderr, "graphitepresent: uploading the window contents failed\n");
    return 1;
  }

  Run whole;
  if (!present(*display, *contents, kWhole, kFrames, whole) || !changeSpaces(*context, *display)) {
    return 1;
  }

  printf("%d frames presented in %lld ms; the first took %lld us. After it, min / median / max:\n",
         kFrames, whole.milliseconds, whole.first);
  report("between presents", whole.intervals);
  report("acquiring", whole.acquiring);
  report("recording", whole.recording);
  report("presenting", whole.presenting);
  if (!display->timesFrames()) {
    printf("  drawing on the GPU: not timed; the device cannot time its work\n");
    return 0;
  }
  if (whole.firstDrawn >= 0) {
    printf("  drawing on the GPU, the first frame: %lld us\n", whole.firstDrawn);
  }
  char label[64];
  snprintf(label, sizeof(label), "drawing on the GPU (%zu of %d timed)", whole.drawing.size(),
           kFrames - 1);
  if (whole.drawing.empty()) {
    printf("  %s\n", label);
  } else {
    report(label, whole.drawing);
  }

  auto sampler = ClockSampler::open();
  if (sampler) {
    printf("Clocks between runs, MHz: graphics %u, data fabric %u.\n",
           sampler->read(AMDGPU_INFO_SENSOR_GFX_SCLK), sampler->read(AMDGPU_INFO_SENSOR_GFX_MCLK));
  } else {
    printf("No clocks: there is no AMD GPU, or it does not report them.\n");
  }

  // Each part on its own: every one but the gradient over a cleared screen, and the whole frame
  // again last, to show whether the GPU's speed changed over the run.
  struct Named {
    const char *name;
    unsigned parts;
  };
  const Named alone[] = {
      {"clearing the screen", 0},  {"the gradient", kGradient}, {"shadows", kShadows},
      {"borders", kBorders},       {"title bars", kTitles},     {"window contents", kContents},
      {"the whole frame", kWhole},
  };
  printf(
      "Drawing on the GPU by part, alone over a cleared screen but for the gradient, each for %d "
      "frames after one, min / median / max:\n",
      kPartFrames - 1);
  for (const auto &part : alone) {
    Run run;
    if (sampler) {
      sampler->start();
    }
    if (!present(*display, *contents, part.parts, kPartFrames, run)) {
      return 1;
    }
    snprintf(label, sizeof(label), "%s (%zu timed)", part.name, run.drawing.size());
    if (run.drawing.empty()) {
      printf("  %s\n", label);
    } else {
      report(label, run.drawing);
    }
    reportClocks(sampler.get());
  }

  // The same frames into a surface Graphite allocates rather than the swapchain's linear image.
  const Named offscreen[] = {alone[0], alone[6]};
  printf("Drawing on the GPU into a surface Graphite allocates, each for %d frames after one, "
         "min / median / max:\n",
         kPartFrames - 1);
  for (const auto &part : offscreen) {
    if (sampler) {
      sampler->start();
    }
    auto times = drawOffscreen(*context, size, part.parts, kPartFrames);
    snprintf(label, sizeof(label), "%s (%zu timed)", part.name, times.size());
    if (times.empty()) {
      printf("  %s\n", label);
    } else {
      report(label, times);
    }
    reportClocks(sampler.get());
  }
  return 0;
}
