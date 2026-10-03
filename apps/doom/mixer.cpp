#include "mixer.h"
#include <algorithm>

namespace desktop::doom {
std::shared_ptr<const Sample> Sample::decode(std::span<const uint8_t> lump) {
  if (lump.size() < 8 || lump[0] != 3 || lump[1] != 0)
    return {};
  uint32_t rate = uint32_t(lump[2]) | uint32_t(lump[3]) << 8;
  uint32_t length = uint32_t(lump[4]) | uint32_t(lump[5]) << 8 | uint32_t(lump[6]) << 16 |
                    uint32_t(lump[7]) << 24;
  if (!rate || length <= 48 || length > lump.size() - 8)
    return {};
  auto sample = std::make_shared<Sample>();
  sample->rate = rate;
  sample->pcm.assign(lump.begin() + 24, lump.begin() + 8 + length - 16);
  return sample;
}

int Mixer::start(std::shared_ptr<const Sample> sample, int channel, int volume, int separation) {
  if (!valid(channel))
    return -1;
  stop(channel);
  if (!sample || !sample->rate || sample->pcm.empty())
    return -1;
  channels_[channel].sample = std::move(sample);
  params(channel, volume, separation);
  return channel;
}

void Mixer::stop(int channel) {
  if (valid(channel))
    channels_[channel] = {};
}
void Mixer::clear() {
  for (auto &channel : channels_)
    channel = {};
}
bool Mixer::playing(int channel) const { return valid(channel) && bool(channels_[channel].sample); }
void Mixer::params(int channel, int volume, int separation) {
  if (!valid(channel))
    return;
  volume = std::clamp(volume, 0, 127);
  separation = std::clamp(separation, 0, 254);
  // Match DoomGeneric's digital backend panning: full-volume center is roughly half gain per ear.
  channels_[channel].left = (254 - separation) * volume / 127;
  channels_[channel].right = separation * volume / 127;
}

void Mixer::render(uint8_t *pcm, uint32_t frames) {
  for (uint32_t frame = 0; frame < frames; ++frame) {
    int64_t left = 0, right = 0;
    for (auto &channel : channels_) {
      if (!channel.sample)
        continue;
      const auto &sample = *channel.sample;
      auto index = channel.phase / rate_;
      auto next = std::min<size_t>(index + 1, sample.pcm.size() - 1);
      int a = (int(sample.pcm[index]) - 128) * 256;
      int b = (int(sample.pcm[next]) - 128) * 256;
      int64_t fraction = static_cast<int64_t>(channel.phase % rate_);
      int64_t value = a + int64_t(b - a) * fraction / rate_;
      left += value * channel.left / 255;
      right += value * channel.right / 255;
      channel.phase += sample.rate;
      if (channel.phase / rate_ >= sample.pcm.size())
        channel = {};
    }
    const uint16_t values[] = {
        static_cast<uint16_t>(std::clamp<int64_t>(left, -32768, 32767)),
        static_cast<uint16_t>(std::clamp<int64_t>(right, -32768, 32767)),
    };
    for (unsigned ear = 0; ear < 2; ++ear) {
      *pcm++ = values[ear] & 255;
      *pcm++ = values[ear] >> 8;
    }
  }
}
} // namespace desktop::doom
