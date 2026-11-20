// Chromium's SpanReader: reading a span from its start, a piece at a time.
#pragma once
#include <base/containers/span.h>
#include <base/numerics/byte_conversions.h>
#include <optional>

namespace base {
template <typename T> class SpanReader {
public:
  template <typename R> explicit SpanReader(R &&buffer) : buffer_(std::forward<R>(buffer)) {}

  std::optional<span<T>> Read(size_t count) {
    if (count > buffer_.size()) {
      return std::nullopt;
    }
    read_ += count;
    return buffer_.take_first(count);
  }
  template <size_t Count> std::optional<span<T, Count>> Read() {
    if (Count > buffer_.size()) {
      return std::nullopt;
    }
    read_ += Count;
    return buffer_.template take_first<Count>();
  }
  bool ReadInto(size_t count, span<T> &out) {
    auto taken = Read(count);
    if (taken) {
      out = *taken;
    }
    return bool(taken);
  }
  template <typename U> bool ReadCopy(span<U> out) {
    auto taken = Read(out.size());
    if (taken) {
      out.copy_from(*taken);
    }
    return bool(taken);
  }
  std::optional<span<T>> Skip(size_t count) { return Read(count); }

#define SPAN_READER_INTEGER(Name, Type)                                                            \
  bool Read##Name##LittleEndian(Type &value) {                                                     \
    auto bytes = Read<sizeof(Type)>();                                                             \
    if (bytes) {                                                                                   \
      value = Name##FromLittleEndian(*bytes);                                                      \
    }                                                                                              \
    return bool(bytes);                                                                            \
  }                                                                                                \
  bool Read##Name##BigEndian(Type &value) {                                                        \
    auto bytes = Read<sizeof(Type)>();                                                             \
    if (bytes) {                                                                                   \
      value = Name##FromBigEndian(*bytes);                                                         \
    }                                                                                              \
    return bool(bytes);                                                                            \
  }
  SPAN_READER_INTEGER(U8, uint8_t)
  SPAN_READER_INTEGER(U16, uint16_t)
  SPAN_READER_INTEGER(U32, uint32_t)
  SPAN_READER_INTEGER(U64, uint64_t)
  SPAN_READER_INTEGER(I8, int8_t)
  SPAN_READER_INTEGER(I16, int16_t)
  SPAN_READER_INTEGER(I32, int32_t)
  SPAN_READER_INTEGER(I64, int64_t)
#undef SPAN_READER_INTEGER

  size_t remaining() const { return buffer_.size(); }
  span<T> remaining_span() const { return buffer_; }
  size_t num_read() const { return read_; }

private:
  span<T> buffer_;
  size_t read_ = 0;
};

template <typename R>
SpanReader(R &&) -> SpanReader<std::remove_reference_t<std::ranges::range_reference_t<R>>>;
} // namespace base
