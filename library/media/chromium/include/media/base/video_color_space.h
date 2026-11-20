// Chromium's VideoColorSpace: a stream's colors as ISO/IEC 23091-2 numbers them, its primaries,
// transfer and matrix, and the range its samples use.
#pragma once
#include <cstdint>
#include <string>
#include <ui/gfx/color_space.h>

namespace media {
class VideoColorSpace {
public:
  enum class PrimaryID : uint8_t {
    INVALID = 0,
    BT709 = 1,
    UNSPECIFIED = 2,
    BT470M = 4,
    BT470BG = 5,
    SMPTE170M = 6,
    SMPTE240M = 7,
    FILM = 8,
    BT2020 = 9,
    SMPTEST428_1 = 10,
    SMPTEST431_2 = 11,
    SMPTEST432_1 = 12,
    EBU_3213_E = 22,
    kMaxValue = EBU_3213_E,
  };
  enum class TransferID : uint8_t {
    INVALID = 0,
    BT709 = 1,
    UNSPECIFIED = 2,
    GAMMA22 = 4,
    GAMMA28 = 5,
    SMPTE170M = 6,
    SMPTE240M = 7,
    LINEAR = 8,
    LOG = 9,
    LOG_SQRT = 10,
    IEC61966_2_4 = 11,
    BT1361_ECG = 12,
    IEC61966_2_1 = 13,
    BT2020_10 = 14,
    BT2020_12 = 15,
    SMPTEST2084 = 16,
    SMPTEST428_1 = 17,
    ARIB_STD_B67 = 18,
    kMaxValue = ARIB_STD_B67,
  };
  enum class MatrixID : uint8_t {
    RGB = 0,
    BT709 = 1,
    UNSPECIFIED = 2,
    FCC = 4,
    BT470BG = 5,
    SMPTE170M = 6,
    SMPTE240M = 7,
    YCOCG = 8,
    BT2020_NCL = 9,
    BT2020_CL = 10,
    YDZDX = 11,
    INVALID = 255,
    kMaxValue = INVALID,
  };

  VideoColorSpace() = default;
  VideoColorSpace(int primaries, int transfer, int matrix, gfx::ColorSpace::RangeID range)
      : primaries_(GetPrimaryID(primaries)), transfer_(GetTransferID(transfer)),
        matrix_(GetMatrixID(matrix)), range_(range) {}
  VideoColorSpace(PrimaryID primaries, TransferID transfer, MatrixID matrix,
                  gfx::ColorSpace::RangeID range)
      : primaries_(primaries), transfer_(transfer), matrix_(matrix), range_(range) {}
  bool operator==(const VideoColorSpace &) const = default;

  // Whether it says anything of its colors.
  bool IsSpecified() const {
    return primaries_ != PrimaryID::UNSPECIFIED || transfer_ != TransferID::UNSPECIFIED ||
           matrix_ != MatrixID::UNSPECIFIED;
  }
  bool IsHDR() const {
    return transfer_ == TransferID::SMPTEST2084 || transfer_ == TransferID::ARIB_STD_B67;
  }

  // Numbers ISO/IEC 23091-2 does not define, or reserves, are INVALID.
  static PrimaryID GetPrimaryID(int primary) {
    switch (primary) {
    case 1:
    case 2:
    case 4:
    case 5:
    case 6:
    case 7:
    case 8:
    case 9:
    case 10:
    case 11:
    case 12:
    case 22:
      return PrimaryID(primary);
    default:
      return PrimaryID::INVALID;
    }
  }
  static TransferID GetTransferID(int transfer) {
    return (transfer >= 1 && transfer <= 18 && transfer != 3) ? TransferID(transfer)
                                                              : TransferID::INVALID;
  }
  static MatrixID GetMatrixID(int matrix) {
    return (matrix >= 0 && matrix <= 11 && matrix != 3) ? MatrixID(matrix) : MatrixID::INVALID;
  }

  static VideoColorSpace REC709() {
    return {PrimaryID::BT709, TransferID::BT709, MatrixID::BT709,
            gfx::ColorSpace::RangeID::LIMITED};
  }
  static VideoColorSpace REC601() {
    return {PrimaryID::SMPTE170M, TransferID::SMPTE170M, MatrixID::SMPTE170M,
            gfx::ColorSpace::RangeID::LIMITED};
  }
  static VideoColorSpace JPEG() {
    return {PrimaryID::BT709, TransferID::IEC61966_2_1, MatrixID::SMPTE170M,
            gfx::ColorSpace::RangeID::FULL};
  }

  std::string ToString() const {
    return "{primary=" + std::to_string(int(primaries_)) +
           ", transfer=" + std::to_string(int(transfer_)) +
           ", matrix=" + std::to_string(int(matrix_)) + ", range=" + std::to_string(int(range_)) +
           "}";
  }

  PrimaryID primaries() const { return primaries_; }
  TransferID transfer() const { return transfer_; }
  MatrixID matrix() const { return matrix_; }
  gfx::ColorSpace::RangeID range() const { return range_; }

private:
  PrimaryID primaries_ = PrimaryID::UNSPECIFIED;
  TransferID transfer_ = TransferID::UNSPECIFIED;
  MatrixID matrix_ = MatrixID::UNSPECIFIED;
  gfx::ColorSpace::RangeID range_ = gfx::ColorSpace::RangeID::INVALID;
};
} // namespace media
