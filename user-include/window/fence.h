#pragma once
#include <base/system/object.h>
#include <cstdint>

namespace desktop::window {
// The user signal a commit's `ready` event end waits for: its producer sets it on the peer end once
// the buffer is drawn. See Window.commit in services/compositor/window.capnp.
inline constexpr uint32_t kFrameReady = userSignal(0);
} // namespace desktop::window
