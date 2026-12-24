#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <media/media.h>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

// Drawing a decoded picture into 32-bit pixels: turned upright, scaled to the size asked for, and
// its samples made into colors. Each pixel is the average of the samples it covers when the picture
// is made smaller, at most four across and four down, and the nearest sample's otherwise. See
// library/media/README.md#drawing.
namespace desktop::media {
namespace {

// The most samples averaged along each side of a pixel's footprint.
constexpr int kMostTaps = 4;

// Fixed point with 16 fractional bits.
constexpr int kShift = 16;

// The bits of a sample drawing keeps: ten of a deeper one, which the fixed point has room for.
constexpr int kMostBits = 10;

// How a matrix's samples of `bits` bits become red, green and blue of 8: Y' scaled, and each of Cb
// and Cr's share of each color, from the matrix's own coefficients and the range the samples cover;
// and what is taken from Y', and from Cb and Cr, first.
struct Coefficients {
  int32_t luma = 0, offset = 0, center = 0;
  int32_t redCr = 0, greenCb = 0, greenCr = 0, blueCb = 0;
};

Coefficients coefficientsFor(uint8_t matrix, bool fullRange, uint32_t height, int bits) {
  // ITU-T H.273's numbers: BT.709, BT.601 (two of them), and BT.2020's non-constant luminance.
  // Unspecified is BT.601 below 720 lines and BT.709 at or above, as players guess.
  double kr = 0.2126, kb = 0.0722;
  if (matrix == 5 || matrix == 6 || (matrix == 2 && height < 720)) {
    kr = 0.299;
    kb = 0.114;
  } else if (matrix == 9 || matrix == 10) {
    kr = 0.2627;
    kb = 0.0593;
  }
  auto kg = 1 - kr - kb;
  auto extra = bits - 8;
  auto lumaScale = 255.0 / (fullRange ? (1 << bits) - 1 : 219 << extra);
  auto chromaScale = 255.0 / (fullRange ? (1 << bits) - 1 : 224 << extra);
  auto fixed = [](double value) {
    return static_cast<int32_t>(std::lround(value * (1 << kShift)));
  };
  Coefficients coefficients;
  coefficients.luma = fixed(lumaScale);
  coefficients.offset = fullRange ? 0 : 16 << extra;
  coefficients.center = 128 << extra;
  coefficients.redCr = fixed(2 * (1 - kr) * chromaScale);
  coefficients.blueCb = fixed(2 * (1 - kb) * chromaScale);
  coefficients.greenCb = fixed(2 * (1 - kb) * kb / kg * chromaScale);
  coefficients.greenCr = fixed(2 * (1 - kr) * kr / kg * chromaScale);
  return coefficients;
}

// A plane's samples, read as `bits` bits whatever their depth.
struct Plane {
  const uint8_t *base = nullptr;
  size_t stride = 0;
  int width = 0, height = 0;
  int bits = 8;
  int shift = 0;     // From the sample's depth to `bits`.
  bool wide = false; // 16-bit samples, as they are when the depth is over 8.

  int at(int x, int y) const {
    if (wide) {
      auto *row = reinterpret_cast<const uint16_t *>(base + static_cast<size_t>(y) * stride);
      return std::min((1 << bits) - 1, row[x] >> shift);
    }
    return base[static_cast<size_t>(y) * stride + static_cast<size_t>(x)];
  }

  // The average of the samples in the rectangle [x0, x1) by [y0, y1), at most kMostTaps along each
  // side, evenly spread.
  int average(float x0, float x1, float y0, float y1) const {
    auto first = [](float from, int limit) {
      return std::clamp(static_cast<int>(std::floor(from)), 0, limit - 1);
    };
    auto last = [](float to, int from, int limit) {
      return std::clamp(static_cast<int>(std::ceil(to)) - 1, from, limit - 1);
    };
    auto left = first(x0, width), right = last(x1, left, width);
    auto top = first(y0, height), bottom = last(y1, top, height);
    auto across = std::min(kMostTaps, right - left + 1);
    auto down = std::min(kMostTaps, bottom - top + 1);
    int sum = 0;
    for (int row = 0; row < down; ++row) {
      auto y = down == 1 ? top : top + (bottom - top) * row / (down - 1);
      for (int column = 0; column < across; ++column) {
        auto x = across == 1 ? left : left + (right - left) * column / (across - 1);
        sum += at(x, y);
      }
    }
    auto count = across * down;
    return (sum + count / 2) / count;
  }
};

// The nearest of a color's 256 values.
uint32_t clamp8(int32_t value) {
  return static_cast<uint32_t>(std::clamp((value + (1 << (kShift - 1))) >> kShift, 0, 255));
}

uint32_t pixel(const Coefficients &coefficients, int luma, int blueDifference, int redDifference) {
  int32_t value = (luma - coefficients.offset) * coefficients.luma;
  auto red = clamp8(value + coefficients.redCr * redDifference);
  auto green =
      clamp8(value - coefficients.greenCb * blueDifference - coefficients.greenCr * redDifference);
  auto blue = clamp8(value + coefficients.blueCb * blueDifference);
  return 0xff000000u | (red << 16) | (green << 8) | blue;
}

// The fewest pixels a picture is drawn in before its rows are shared among threads, and the most
// threads, as many as the decoders use.
constexpr size_t kThreadedPixels = 256 * 1024;
constexpr unsigned kMostThreads = 4;

// Threads kept for drawing large pictures' bands, started the first time one is drawn and kept for
// the life of the process, so that drawing a picture starts none. Any thread may draw at once: each
// drawing's bands go to whichever kept threads are free and to the thread drawing, which draws
// them all itself where none is.
class Bands {
public:
  static Bands &shared() {
    // Never destroyed, as its threads wait for work for as long as the process lasts.
    static auto *bands = new Bands;
    return *bands;
  }

  // Calls `band` once with each of [0, count), on this thread and the kept ones, and returns once
  // every call has.
  void run(unsigned count, const std::function<void(unsigned)> &band) {
    auto job = std::make_shared<Job>(count, band);
    {
      std::lock_guard guard(lock_);
      start();
      jobs_.push_back(job);
    }
    waiting_.notify_all();
    job->work();
    {
      std::unique_lock held(job->lock);
      job->finished.wait(held, [&job] { return job->done == job->count; });
    }
    std::lock_guard guard(lock_);
    std::erase(jobs_, job);
  }

private:
  struct Job {
    Job(unsigned count, const std::function<void(unsigned)> &band) : count(count), band(band) {}

    // Draws the bands no thread has taken yet, until none is left.
    void work() {
      for (;;) {
        auto index = next.fetch_add(1);
        if (index >= count) {
          return;
        }
        band(index);
        std::lock_guard guard(lock);
        if (++done == count) {
          finished.notify_all();
        }
      }
    }

    const unsigned count;
    // The drawing's, which outlives every call, since it waits for them all.
    const std::function<void(unsigned)> &band;
    std::atomic<unsigned> next{0};
    std::mutex lock;
    std::condition_variable finished;
    unsigned done = 0;
  };

  // Starts the kept threads, the first time; under lock_.
  void start() {
    if (started_) {
      return;
    }
    started_ = true;
    auto threads = std::clamp(std::thread::hardware_concurrency(), 1u, kMostThreads);
    for (unsigned made = 1; made < threads; ++made) {
      try {
        std::thread([this] { serve(); }).detach();
      } catch (const std::exception &) {
        break;
      }
    }
  }

  // A kept thread: takes bands from the oldest drawing that has any left.
  void serve() {
    std::unique_lock held(lock_);
    for (;;) {
      while (!jobs_.empty() && jobs_.front()->next.load() >= jobs_.front()->count) {
        jobs_.pop_front();
      }
      if (jobs_.empty()) {
        waiting_.wait(held);
        continue;
      }
      auto job = jobs_.front();
      held.unlock();
      job->work();
      held.lock();
    }
  }

  std::mutex lock_;
  std::condition_variable waiting_;
  std::deque<std::shared_ptr<Job>> jobs_;
  bool started_ = false;
};

// Calls `rows` with bands of [0, height), on up to kMostThreads threads for a large picture.
template <typename Rows> void banded(uint32_t width, uint32_t height, Rows rows) {
  auto threads = static_cast<size_t>(width) * height < kThreadedPixels
                     ? 1u
                     : std::clamp(std::thread::hardware_concurrency(), 1u, kMostThreads);
  if (threads <= 1 || height < threads * 2) {
    rows(0u, height);
    return;
  }
  // Even rows to each, so a band of a 4:2:0 picture starts on a pair of rows.
  auto band = (height / threads + 1) & ~1u;
  Bands::shared().run((height + band - 1) / band, [&](unsigned index) {
    auto from = index * band;
    rows(from, std::min(height, from + band));
  });
}

// A 4:2:0 picture drawn upright at its own size, as draw() would draw it, without the arithmetic
// that scaling takes: each pixel its own luma sample, and the chroma of the samples its footprint
// halved touches, one to four of them, averaged.
template <typename Sample>
void drawHalves(const Picture &picture, const Coefficients &coefficients, int bits, uint32_t *into,
                size_t rowBytes) {
  auto width = picture.width, height = picture.height;
  auto chromaWidth = (width + 1) / 2, chromaHeight = (height + 1) / 2;
  auto most = (1 << bits) - 1;
  auto shift = picture.depth > 8 ? picture.depth - bits : 0;
  auto sample = [shift, most](Sample value) {
    return std::min(most, static_cast<int>(value) >> shift);
  };
  auto rowOf = [&](int plane, uint32_t y) {
    return reinterpret_cast<const Sample *>(picture.planes[plane] + y * picture.strides[plane]);
  };
  banded(width, height, [&](uint32_t from, uint32_t to) {
    // Each chroma column's two rows summed, for the row being drawn.
    std::vector<int> blue(chromaWidth), red(chromaWidth);
    for (auto y = from; y < to; ++y) {
      auto first = y / 2, second = (y & 1) && first + 1 < chromaHeight ? first + 1 : first;
      const auto *cb0 = rowOf(1, first), *cb1 = rowOf(1, second);
      const auto *cr0 = rowOf(2, first), *cr1 = rowOf(2, second);
      for (uint32_t x = 0; x < chromaWidth; ++x) {
        blue[x] = sample(cb0[x]) + sample(cb1[x]);
        red[x] = sample(cr0[x]) + sample(cr1[x]);
      }
      const auto *luma = rowOf(0, y);
      auto *row = reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(into) + y * rowBytes);
      for (uint32_t x = 0; x < width; ++x) {
        auto left = x / 2, right = (x & 1) && left + 1 < chromaWidth ? left + 1 : left;
        // Four taps, some the same, averaged as draw() averages the distinct ones.
        auto blueDifference = ((blue[left] + blue[right] + 2) >> 2) - coefficients.center;
        auto redDifference = ((red[left] + red[right] + 2) >> 2) - coefficients.center;
        row[x] = pixel(coefficients, sample(luma[x]), blueDifference, redDifference);
      }
    }
  });
}
} // namespace

std::shared_ptr<const SharedSamples> shareSamples(const Picture &picture) {
  if (!picture.frame || picture.chroma != Picture::Chroma::kHalf420) {
    return nullptr;
  }
  return picture.frame->share();
}

bool copySamples(const Picture &picture, uint8_t *luma, size_t lumaStride, uint8_t *chroma,
                 size_t chromaStride) {
  if (picture.width == 0 || picture.height == 0 || !luma || !chroma ||
      picture.chroma != Picture::Chroma::kHalf420) {
    return false;
  }
  if (picture.frame) {
    return picture.frame->copySamples(luma, lumaStride, chroma, chromaStride);
  }
  if (!picture.planes[0] || !picture.planes[1] || !picture.planes[2]) {
    return false;
  }
  auto chromaWidth = (picture.width + 1) / 2, chromaHeight = (picture.height + 1) / 2;
  if (picture.depth <= 8) {
    for (uint32_t y = 0; y < picture.height; ++y) {
      std::memcpy(luma + y * lumaStride, picture.planes[0] + y * picture.strides[0], picture.width);
    }
    for (uint32_t y = 0; y < chromaHeight; ++y) {
      const auto *blue = picture.planes[1] + y * picture.strides[1];
      const auto *red = picture.planes[2] + y * picture.strides[2];
      auto *row = chroma + y * chromaStride;
      for (uint32_t x = 0; x < chromaWidth; ++x) {
        row[2 * x] = blue[x];
        row[2 * x + 1] = red[x];
      }
    }
    return true;
  }

  // Deeper samples move to the highest bits of their 16, as P010 holds them.
  auto shift = 16 - std::min<int>(picture.depth, 16);
  for (uint32_t y = 0; y < picture.height; ++y) {
    const auto *from =
        reinterpret_cast<const uint16_t *>(picture.planes[0] + y * picture.strides[0]);
    auto *row = reinterpret_cast<uint16_t *>(luma + y * lumaStride);
    for (uint32_t x = 0; x < picture.width; ++x) {
      row[x] = static_cast<uint16_t>(from[x] << shift);
    }
  }
  for (uint32_t y = 0; y < chromaHeight; ++y) {
    const auto *blue =
        reinterpret_cast<const uint16_t *>(picture.planes[1] + y * picture.strides[1]);
    const auto *red =
        reinterpret_cast<const uint16_t *>(picture.planes[2] + y * picture.strides[2]);
    auto *row = reinterpret_cast<uint16_t *>(chroma + y * chromaStride);
    for (uint32_t x = 0; x < chromaWidth; ++x) {
      row[2 * x] = static_cast<uint16_t>(blue[x] << shift);
      row[2 * x + 1] = static_cast<uint16_t>(red[x] << shift);
    }
  }
  return true;
}

bool draw(const Picture &picture, int rotation, uint32_t *into, uint32_t width, uint32_t height,
          size_t rowBytes) {
  if (!into || width == 0 || height == 0 || picture.width == 0 || picture.height == 0) {
    return true;
  }
  if (picture.frame) {
    return picture.frame->draw(rotation, into, width, height, rowBytes);
  }
  auto turned = rotation == 90 || rotation == 270;
  // The picture's size upright, which the pixels are scaled from.
  auto uprightWidth = static_cast<float>(turned ? picture.height : picture.width);
  auto uprightHeight = static_cast<float>(turned ? picture.width : picture.height);
  auto scaleX = uprightWidth / static_cast<float>(width);
  auto scaleY = uprightHeight / static_cast<float>(height);

  auto wide = picture.depth > 8;
  auto bits = wide ? std::min<int>(picture.depth, kMostBits) : 8;
  auto shift = wide ? picture.depth - bits : 0;
  auto storedWidth = static_cast<int>(picture.width),
       storedHeight = static_cast<int>(picture.height);
  Plane luma{picture.planes[0], picture.strides[0], storedWidth, storedHeight, bits, shift, wide};
  int chromaX = 1, chromaY = 1;
  if (picture.chroma == Picture::Chroma::kHalf420) {
    chromaX = chromaY = 2;
  } else if (picture.chroma == Picture::Chroma::kHalf422) {
    chromaX = 2;
  }
  auto chromaWidth = (storedWidth + chromaX - 1) / chromaX;
  auto chromaHeight = (storedHeight + chromaY - 1) / chromaY;
  Plane cb{picture.planes[1], picture.strides[1], chromaWidth, chromaHeight, bits, shift, wide};
  Plane cr{picture.planes[2], picture.strides[2], chromaWidth, chromaHeight, bits, shift, wide};
  auto gray = picture.chroma == Picture::Chroma::kGray || !picture.planes[1] || !picture.planes[2];
  auto coefficients =
      coefficientsFor(picture.color.matrix, picture.color.fullRange, picture.height, bits);

  // Rows `from` to `to`, a pixel at a time, each the average of the samples its footprint covers.
  auto drawRows = [&](uint32_t from, uint32_t to) {
    for (auto y = from; y < to; ++y) {
      auto *row = reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(into) + y * rowBytes);
      // The rectangle this row covers upright.
      auto top = static_cast<float>(y) * scaleY;
      auto bottom = top + std::max(scaleY, 1.0f);
      for (uint32_t x = 0; x < width; ++x) {
        auto left = static_cast<float>(x) * scaleX;
        auto right = left + std::max(scaleX, 1.0f);
        // The same rectangle in the picture as it is stored.
        float x0 = left, x1 = right, y0 = top, y1 = bottom;
        if (rotation == 90) {
          x0 = top, x1 = bottom;
          y0 = picture.height - right, y1 = picture.height - left;
        } else if (rotation == 180) {
          x0 = picture.width - right, x1 = picture.width - left;
          y0 = picture.height - bottom, y1 = picture.height - top;
        } else if (rotation == 270) {
          x0 = picture.width - bottom, x1 = picture.width - top;
          y0 = left, y1 = right;
        }
        int32_t blueDifference = 0, redDifference = 0;
        if (!gray) {
          auto cx0 = x0 / chromaX, cx1 = std::max(x1 / chromaX, cx0 + 1);
          auto cy0 = y0 / chromaY, cy1 = std::max(y1 / chromaY, cy0 + 1);
          blueDifference = cb.average(cx0, cx1, cy0, cy1) - coefficients.center;
          redDifference = cr.average(cx0, cx1, cy0, cy1) - coefficients.center;
        }
        row[x] = pixel(coefficients, luma.average(x0, x1, y0, y1), blueDifference, redDifference);
      }
    }
  };

  // At its own size and upright, as a film is drawn for a surface no smaller than it, without the
  // arithmetic of scaling.
  if (rotation == 0 && !gray && picture.chroma == Picture::Chroma::kHalf420 &&
      width == picture.width && height == picture.height) {
    if (wide) {
      drawHalves<uint16_t>(picture, coefficients, bits, into, rowBytes);
    } else {
      drawHalves<uint8_t>(picture, coefficients, bits, into, rowBytes);
    }
    return true;
  }
  banded(width, height, drawRows);
  return true;
}
} // namespace desktop::media
