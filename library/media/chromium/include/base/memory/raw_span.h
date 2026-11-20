// Chromium's raw_span, a span whose pointer is a raw_ptr, as a plain span.
#pragma once
#include <base/containers/span.h>
#include <base/memory/raw_ptr.h>

namespace base {
template <typename T, RawPtrTraits = kEmpty, size_t Extent = dynamic_extent>
using raw_span = span<T, Extent>;
} // namespace base
