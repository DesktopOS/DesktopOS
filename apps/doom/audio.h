#pragma once
#include "mixer.h"
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <map>
#include <playback.capnp.h>
#include <playback.rpc.h>

extern "C" {
#include "i_sound.h"
}

namespace desktop::doom {
class Sound {
public:
  explicit Sound(base::Executor &executor);
  base::Async<bool> open(bool prefix);
  base::Async<bool> shutdown();
  // Cancel the transport before draining the executor, keeping all dependencies alive.
  void cancel();
  int lump(sfxinfo_t *sfx) const;
  int start(sfxinfo_t *sfx, int channel, int volume, int separation);
  Mixer &mixer() { return mixer_; }

private:
  base::Task produce();
  void failed(const char *message);
  base::Executor &executor_;
  Mixer mixer_;
  base::Channel channel_;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Audio::Client> audio_;
  base::Pageset pages_;
  base::Vmar mapping_;
  uint8_t *pool_ = nullptr;
  uint64_t poolSize_ = 0;
  uint32_t frames_ = 0;
  unsigned depth_ = 0;
  bool active_ = false;
  bool configured_ = false;
  bool prefix_ = true;
  std::map<int, std::shared_ptr<const Sample>> cache_;
  size_t cacheBytes_ = 0;
};
} // namespace desktop::doom
