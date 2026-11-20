#include <algorithm>
#include <cmath>
#include <media/media.h>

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

// How a matrix's samples, already moved to 8 bits, become red, green and blue: Y' scaled, and
// each of Cb and Cr's share of each color, from the matrix's own coefficients and the range the
// samples cover.
struct Coefficients {
  int32_t luma = 0, offset = 0;
  int32_t redCr = 0, greenCb = 0, greenCr = 0, blueCb = 0;
};

Coefficients coefficientsFor(uint8_t matrix, bool fullRange, uint32_t height) {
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
  auto lumaScale = fullRange ? 1.0 : 255.0 / 219.0;
  auto chromaScale = fullRange ? 1.0 : 255.0 / 224.0;
  auto fixed = [](double value) {
    return static_cast<int32_t>(std::lround(value * (1 << kShift)));
  };
  Coefficients coefficients;
  coefficients.luma = fixed(lumaScale);
  coefficients.offset = fullRange ? 0 : 16;
  coefficients.redCr = fixed(2 * (1 - kr) * chromaScale);
  coefficients.blueCb = fixed(2 * (1 - kb) * chromaScale);
  coefficients.greenCb = fixed(2 * (1 - kb) * kb / kg * chromaScale);
  coefficients.greenCr = fixed(2 * (1 - kr) * kr / kg * chromaScale);
  return coefficients;
}

// A plane's samples, read as 8 bits whatever their depth.
struct Plane {
  const uint8_t *base = nullptr;
  size_t stride = 0;
  int width = 0, height = 0;
  int shift = 0; // From the sample's depth to 8 bits; 16-bit samples when the depth is over 8.
  bool wide = false;

  int at(int x, int y) const {
    if (wide) {
      auto *row = reinterpret_cast<const uint16_t *>(base + static_cast<size_t>(y) * stride);
      return std::min(255, row[x] >> shift);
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
    return sum / (across * down);
  }
};

uint32_t clamp8(int32_t value) {
  return static_cast<uint32_t>(std::clamp(value >> kShift, 0, 255));
}
} // namespace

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
  auto shift = wide ? picture.depth - 8 : 0;
  auto storedWidth = static_cast<int>(picture.width),
       storedHeight = static_cast<int>(picture.height);
  Plane luma{picture.planes[0], picture.strides[0], storedWidth, storedHeight, shift, wide};
  int chromaX = 1, chromaY = 1;
  if (picture.chroma == Picture::Chroma::kHalf420) {
    chromaX = chromaY = 2;
  } else if (picture.chroma == Picture::Chroma::kHalf422) {
    chromaX = 2;
  }
  auto chromaWidth = (storedWidth + chromaX - 1) / chromaX;
  auto chromaHeight = (storedHeight + chromaY - 1) / chromaY;
  Plane cb{picture.planes[1], picture.strides[1], chromaWidth, chromaHeight, shift, wide};
  Plane cr{picture.planes[2], picture.strides[2], chromaWidth, chromaHeight, shift, wide};
  auto gray = picture.chroma == Picture::Chroma::kGray || !picture.planes[1] || !picture.planes[2];
  auto coefficients = coefficientsFor(picture.matrix, picture.fullRange, picture.height);

  for (uint32_t y = 0; y < height; ++y) {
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
      int32_t value = (luma.average(x0, x1, y0, y1) - coefficients.offset) * coefficients.luma;
      int32_t blueDifference = 0, redDifference = 0;
      if (!gray) {
        auto cx0 = x0 / chromaX, cx1 = std::max(x1 / chromaX, cx0 + 1);
        auto cy0 = y0 / chromaY, cy1 = std::max(y1 / chromaY, cy0 + 1);
        blueDifference = cb.average(cx0, cx1, cy0, cy1) - 128;
        redDifference = cr.average(cx0, cx1, cy0, cy1) - 128;
      }
      auto red = clamp8(value + coefficients.redCr * redDifference);
      auto green = clamp8(value - coefficients.greenCb * blueDifference -
                          coefficients.greenCr * redDifference);
      auto blue = clamp8(value + coefficients.blueCb * blueDifference);
      row[x] = 0xff000000u | (red << 16) | (green << 8) | blue;
    }
  }
  return true;
}
} // namespace desktop::media
