// Chromium's DecoderBuffer: one coded frame's bytes, as a decoder is given them, and when it is
// presented.
#pragma once
#include <base/containers/span.h>
#include <base/memory/ref_counted.h>
#include <base/time/time.h>
#include <cstdint>
#include <media/base/decoder_buffer_side_data.h>
#include <media/base/decrypt_config.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace media {
class DecoderBuffer : public base::RefCountedThreadSafe<DecoderBuffer> {
public:
  explicit DecoderBuffer(std::vector<uint8_t> data) : data_(std::move(data)) {}
  // One of `size` zeros.
  explicit DecoderBuffer(size_t size) : data_(size) {}
  static scoped_refptr<DecoderBuffer> CopyFrom(base::span<const uint8_t> data) {
    return base::MakeRefCounted<DecoderBuffer>(std::vector<uint8_t>(data.begin(), data.end()));
  }

  const uint8_t *data() const { return data_.data(); }
  size_t size() const { return data_.size(); }
  bool empty() const { return data_.empty(); }
  const uint8_t *begin() const { return data_.data(); }
  const uint8_t *end() const { return data_.data() + data_.size(); }
  base::span<const uint8_t> AsSpan() const { return data_; }

  base::TimeDelta timestamp() const { return timestamp_; }
  void set_timestamp(base::TimeDelta timestamp) { timestamp_ = timestamp; }
  bool is_key_frame() const { return key_; }
  void set_is_key_frame(bool key) { key_ = key; }
  bool end_of_stream() const { return false; }

  // Set only by Chromium's tests: the system decodes no protected content.
  const DecryptConfig *decrypt_config() const { return decrypt_config_.get(); }
  void set_decrypt_config(std::unique_ptr<DecryptConfig> config) {
    decrypt_config_ = std::move(config);
  }
  const DecoderBufferSideData *side_data() const { return side_data_ ? &*side_data_ : nullptr; }
  DecoderBufferSideData &WritableSideData() {
    if (!side_data_) {
      side_data_.emplace();
    }
    return *side_data_;
  }

  std::string AsHumanReadableString(bool = false) const {
    return "size=" + std::to_string(size()) +
           ", timestamp=" + std::to_string(timestamp_.InMicroseconds());
  }

private:
  friend class base::RefCountedThreadSafe<DecoderBuffer>;
  ~DecoderBuffer() = default;

  std::vector<uint8_t> data_;
  base::TimeDelta timestamp_;
  bool key_ = false;
  std::optional<DecoderBufferSideData> side_data_;
  std::unique_ptr<DecryptConfig> decrypt_config_;
};
} // namespace media
