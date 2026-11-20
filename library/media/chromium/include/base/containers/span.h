// Chromium's span: std::span, with the methods Chromium adds to it that its media code uses, which
// check their bounds.
#pragma once
#include <algorithm>
#include <array>
#include <base/logging.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

namespace base {
inline constexpr size_t dynamic_extent = std::dynamic_extent;

template <typename T, size_t N = dynamic_extent, typename = T *> class span;

namespace internal {
template <typename T> struct IsSpan : std::false_type {};
template <typename T, size_t N, typename P> struct IsSpan<span<T, N, P>> : std::true_type {};

// The extent a range is known to have from its type, or dynamic_extent.
template <typename R> constexpr size_t staticExtent() {
  using Plain = std::remove_cvref_t<R>;
  if constexpr (std::is_array_v<Plain>) {
    return std::extent_v<Plain>;
  } else if constexpr (requires { std::tuple_size<Plain>::value; }) {
    return std::tuple_size<Plain>::value;
  } else if constexpr (requires { Plain::extent; }) {
    return Plain::extent;
  } else {
    return dynamic_extent;
  }
}
} // namespace internal

template <typename T, size_t N, typename> class span : public std::span<T, N> {
  using Base = std::span<T, N>;

public:
  using Base::Base;
  using typename Base::element_type;
  using typename Base::iterator;
  using typename Base::value_type;

  constexpr span() noexcept
    requires(N == 0 || N == dynamic_extent)
  = default;
  constexpr span(const Base &other) noexcept : Base(other) {}
  template <typename U, size_t M, typename P>
    requires(std::is_convertible_v<U (*)[], T (*)[]> &&
             (N == dynamic_extent || M == dynamic_extent || N == M))
  constexpr explicit(N != dynamic_extent && M == dynamic_extent)
      span(const span<U, M, P> &other) noexcept
      : Base(other.data(), other.size()) {}
  constexpr span(const span &) noexcept = default;
  constexpr span &operator=(const span &) noexcept = default;

  template <size_t Count> constexpr span<T, Count> first() const {
    return span<T, Count>(Base::template first<Count>());
  }
  constexpr span<T> first(size_t count) const {
    CHECK(count <= this->size());
    return span<T>(Base::first(count));
  }
  template <size_t Count> constexpr span<T, Count> last() const {
    return span<T, Count>(Base::template last<Count>());
  }
  constexpr span<T> last(size_t count) const {
    CHECK(count <= this->size());
    return span<T>(Base::last(count));
  }
  template <size_t Offset, size_t Count = dynamic_extent> constexpr auto subspan() const {
    auto taken = Base::template subspan<Offset, Count>();
    return span<T, decltype(taken)::extent>(taken);
  }
  constexpr span<T> subspan(size_t offset, size_t count = dynamic_extent) const {
    CHECK(offset <= this->size());
    CHECK(count == dynamic_extent || count <= this->size() - offset);
    return span<T>(Base::subspan(offset, count));
  }

  constexpr std::pair<span<T>, span<T>> split_at(size_t offset) const {
    return {first(offset), subspan(offset)};
  }
  template <size_t Offset> constexpr auto split_at() const {
    return std::pair{first<Offset>(), subspan<Offset>()};
  }

  // Takes the first elements off a span of no fixed extent, and gives them.
  template <size_t Count>
  constexpr span<T, Count> take_first()
    requires(N == dynamic_extent)
  {
    CHECK(Count <= this->size());
    auto taken = first<Count>();
    static_cast<Base &>(*this) = Base::subspan(Count);
    return taken;
  }
  constexpr span<T> take_first(size_t count)
    requires(N == dynamic_extent)
  {
    auto taken = first(count);
    static_cast<Base &>(*this) = Base::subspan(count);
    return taken;
  }
  constexpr T &take_first_elem()
    requires(N == dynamic_extent)
  {
    CHECK(!this->empty());
    auto &taken = this->front();
    static_cast<Base &>(*this) = Base::subspan(1);
    return taken;
  }

  // Copies `other`, which has as many elements, into this.
  template <typename R> constexpr void copy_from(R &&other) const {
    span<const T> source(std::forward<R>(other));
    CHECK(source.size() == this->size());
    std::ranges::copy(source, this->begin());
  }
  template <typename R> constexpr void copy_from_nonoverlapping(R &&other) const {
    copy_from(std::forward<R>(other));
  }
  // Copies `other`, which has no more elements, into the start of this.
  template <typename R> constexpr void copy_prefix_from(R &&other) const {
    span<const T> source(std::forward<R>(other));
    first(source.size()).copy_from(source);
  }

  template <size_t Count> constexpr std::optional<span<T, Count>> to_fixed_extent() const {
    if (this->size() != Count) {
      return std::nullopt;
    }
    return span<T, Count>(this->data(), Count);
  }

  constexpr T &operator[](size_t index) const {
    CHECK(index < this->size());
    return Base::operator[](index);
  }
  constexpr T &at(size_t index) const { return (*this)[index]; }
  constexpr T &front() const {
    CHECK(!this->empty());
    return Base::front();
  }
  constexpr T &back() const {
    CHECK(!this->empty());
    return Base::back();
  }

  friend constexpr bool operator==(span left, span right)
    requires std::equality_comparable<T>
  {
    return std::ranges::equal(left, right);
  }
};

template <typename I, typename E>
span(I, E) -> span<std::remove_reference_t<std::iter_reference_t<I>>>;
template <typename T, size_t N> span(T (&)[N]) -> span<T, N>;
template <typename T, size_t N> span(std::array<T, N> &) -> span<T, N>;
template <typename T, size_t N> span(const std::array<T, N> &) -> span<const T, N>;
template <typename T, size_t N> span(std::span<T, N>) -> span<T, N>;
template <typename R>
  requires(!internal::IsSpan<std::remove_cvref_t<R>>::value)
span(R &&) -> span<std::remove_reference_t<std::ranges::range_reference_t<R>>,
                   internal::staticExtent<R>()>;

// A span of one object.
template <typename T> constexpr span<T, 1> span_from_ref(T &object) {
  return span<T, 1>(&object, 1);
}

// The bytes of a range's elements, or of an object that is not a range.
template <typename R> auto as_byte_span(const R &range) {
  if constexpr (std::ranges::contiguous_range<const R &>) {
    using Element = std::remove_reference_t<std::ranges::range_reference_t<const R &>>;
    constexpr auto extent = internal::staticExtent<R>();
    using Bytes =
        span<const uint8_t, extent == dynamic_extent ? dynamic_extent : extent * sizeof(Element)>;
    return Bytes(reinterpret_cast<const uint8_t *>(std::ranges::data(range)),
                 std::ranges::size(range) * sizeof(Element));
  } else {
    static_assert(std::is_trivially_copyable_v<R>);
    return span<const uint8_t, sizeof(R)>(reinterpret_cast<const uint8_t *>(&range), sizeof(R));
  }
}
template <typename R> auto as_writable_byte_span(R &range) {
  if constexpr (std::ranges::contiguous_range<R &>) {
    using Element = std::remove_reference_t<std::ranges::range_reference_t<R &>>;
    constexpr auto extent = internal::staticExtent<R>();
    using Bytes =
        span<uint8_t, extent == dynamic_extent ? dynamic_extent : extent * sizeof(Element)>;
    return Bytes(reinterpret_cast<uint8_t *>(std::ranges::data(range)),
                 std::ranges::size(range) * sizeof(Element));
  } else {
    static_assert(std::is_trivially_copyable_v<R>);
    return span<uint8_t, sizeof(R)>(reinterpret_cast<uint8_t *>(&range), sizeof(R));
  }
}
template <typename T, size_t N> auto as_bytes(span<T, N> elements) {
  return span<const uint8_t, N == dynamic_extent ? dynamic_extent : N * sizeof(T)>(
      reinterpret_cast<const uint8_t *>(elements.data()), elements.size_bytes());
}
template <typename T, size_t N> auto as_writable_bytes(span<T, N> elements) {
  return span<uint8_t, N == dynamic_extent ? dynamic_extent : N * sizeof(T)>(
      reinterpret_cast<uint8_t *>(elements.data()), elements.size_bytes());
}
template <typename T> auto byte_span_from_ref(T &object) { return as_writable_byte_span(object); }
template <typename T> auto byte_span_from_ref(const T &object) { return as_byte_span(object); }
inline span<const char> as_chars(span<const uint8_t> bytes) {
  return span<const char>(reinterpret_cast<const char *>(bytes.data()), bytes.size());
}
inline std::string_view as_string_view(span<const uint8_t> bytes) {
  return std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size());
}
} // namespace base
