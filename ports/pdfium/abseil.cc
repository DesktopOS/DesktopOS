// The one function of Abseil's hash table sampling that its hash tables call. Sampling is compiled
// in only where ABSL_INTERNAL_HASHTABLEZ_SAMPLE is defined, which Abseil's own builds never do, and
// without it hashtablez_sampler.cc defines this as below. That file also holds the sampler, which
// needs Abseil's mutex, clock and stack traces, none of which PDFium uses otherwise, so this takes
// its place. See README.md.
#include "absl/container/internal/hashtablez_sampler.h"

namespace absl {
ABSL_NAMESPACE_BEGIN
namespace container_internal {
HashtablezInfoHandle ForcedTrySample(size_t, size_t, size_t, uint16_t) {
  return HashtablezInfoHandle{nullptr};
}
} // namespace container_internal
ABSL_NAMESPACE_END
} // namespace absl
