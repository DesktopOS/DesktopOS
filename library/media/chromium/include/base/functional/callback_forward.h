// Declares Chromium's callbacks; see base/functional/callback.h.
#pragma once

namespace base {
template <typename Signature> class RepeatingCallback;
template <typename Signature> class OnceCallback;
using RepeatingClosure = RepeatingCallback<void()>;
using OnceClosure = OnceCallback<void()>;
} // namespace base
