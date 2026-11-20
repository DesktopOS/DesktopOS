// Chromium's flat_map, a sorted vector, as std::map, whose interface it shares, with the erasure
// Chromium's containers offer.
#pragma once
#include <base/containers/contains.h>
#include <functional>
#include <map>

namespace base {
template <typename K, typename V, typename Compare = std::less<>>
using flat_map = std::map<K, V, Compare>;

template <typename Container, typename Predicate>
size_t EraseIf(Container &container, Predicate predicate) {
  return std::erase_if(container, predicate);
}
} // namespace base
