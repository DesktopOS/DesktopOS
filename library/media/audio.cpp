#include <aacdecoder_lib.h>
#include <algorithm>
#include <media/media.h>
#include <opus_multistream.h>
#include <string>

// Decoding sound: AAC with Fraunhofer's FDK AAC, and Opus with libopus. Each gives one or two
// channels, mixing or choosing a stream's front left and right where it has more. See
// library/media/README.md#decoders.
namespace desktop::media {
namespace {

// AAC, raw frames configured by the audio specific config the container carries. The decoder says
// its rate and channels once it has decoded a frame, since SBR and parametric stereo, which the
// config need not mention, double the rate and the channels.
class Aac : public AudioDecoder {
public:
  bool open(const Track &track) {
    if (track.config.empty()) {
      return false;
    }
    handle_ = aacDecoder_Open(TT_MP4_RAW, 1);
    if (!handle_) {
      return false;
    }
    auto config = track.config;
    UCHAR *configs[] = {config.data()};
    UINT sizes[] = {static_cast<UINT>(config.size())};
    if (aacDecoder_ConfigRaw(handle_, configs, sizes) != AAC_DEC_OK) {
      return false;
    }
    // A stream with more channels is mixed down to two.
    aacDecoder_SetParam(handle_, AAC_PCM_MAX_OUTPUT_CHANNELS, 2);
    rate = track.rate;
    channels = std::clamp(track.channels, 1u, 2u);
    delay = track.delay;
    return true;
  }

  ~Aac() override {
    if (handle_) {
      aacDecoder_Close(handle_);
    }
  }

  bool decode(const Packet &packet, std::vector<int16_t> &into) override {
    if (packet.data.empty()) {
      return true;
    }
    auto data = packet.data;
    UCHAR *bytes = data.data();
    UINT size = static_cast<UINT>(data.size());
    UINT valid = size;
    if (aacDecoder_Fill(handle_, &bytes, &size, &valid) != AAC_DEC_OK) {
      return false;
    }
    auto error =
        aacDecoder_DecodeFrame(handle_, buffer_.data(), static_cast<INT>(buffer_.size()), 0);
    if (error == AAC_DEC_NOT_ENOUGH_BITS) {
      return true;
    }
    if (error != AAC_DEC_OK) {
      return false;
    }
    const auto *information = aacDecoder_GetStreamInfo(handle_);
    if (!information || information->numChannels <= 0 || information->numChannels > 2 ||
        information->frameSize <= 0 || information->sampleRate <= 0) {
      return false;
    }
    rate = static_cast<uint32_t>(information->sampleRate);
    channels = static_cast<uint32_t>(information->numChannels);
    auto samples = static_cast<size_t>(information->frameSize) * channels;
    samples = std::min(samples, buffer_.size());
    into.insert(into.end(), buffer_.begin(), buffer_.begin() + static_cast<ptrdiff_t>(samples));
    return true;
  }

  void reset() override { aacDecoder_SetParam(handle_, AAC_TPDEC_CLEAR_BUFFER, 1); }

private:
  HANDLE_AACDECODER handle_ = nullptr;
  // A frame of up to 2,048 samples (with SBR) a channel, for up to eight channels before mixing.
  std::vector<INT_PCM> buffer_ = std::vector<INT_PCM>(2048 * 8);
};

// Opus, configured by its identification header, which says its channels, how its streams map to
// them, how many samples come before the presentation, and a gain.
class Opus : public AudioDecoder {
public:
  bool open(const Track &track) {
    const auto &head = track.config;
    if (head.size() < 19 || std::string(head.begin(), head.begin() + 8) != "OpusHead") {
      return false;
    }
    channelsIn_ = head[9];
    auto preSkip = static_cast<uint64_t>(head[10] | (head[11] << 8));
    auto gain = static_cast<int16_t>(head[16] | (head[17] << 8));
    auto family = head[18];
    int streams = 1, coupled = channelsIn_ > 1 ? 1 : 0;
    std::vector<uint8_t> mapping{0, 1};
    if (family != 0) {
      if (head.size() < 21u + channelsIn_) {
        return false;
      }
      streams = head[19];
      coupled = head[20];
      mapping.assign(head.begin() + 21, head.begin() + 21 + channelsIn_);
    } else if (channelsIn_ > 2) {
      return false;
    }
    if (channelsIn_ == 0 || channelsIn_ > 8) {
      return false;
    }
    int error = 0;
    decoder_ = opus_multistream_decoder_create(48000, channelsIn_, streams, coupled, mapping.data(),
                                               &error);
    if (!decoder_ || error != OPUS_OK) {
      return false;
    }
    opus_multistream_decoder_ctl(decoder_, OPUS_SET_GAIN(gain));
    rate = 48000;
    channels = std::min(channelsIn_, 2u);
    delay = std::max(preSkip, track.delay);
    // Vorbis's order, which Opus's mapping family 1 uses: the front right is the third channel of
    // three and of five or more, where the second is the center.
    right_ = channelsIn_ == 3 || channelsIn_ >= 5 ? 2 : 1;
    return true;
  }

  ~Opus() override {
    if (decoder_) {
      opus_multistream_decoder_destroy(decoder_);
    }
  }

  bool decode(const Packet &packet, std::vector<int16_t> &into) override {
    auto frames = opus_multistream_decode(decoder_, packet.data.data(),
                                          static_cast<opus_int32>(packet.data.size()),
                                          buffer_.data(), kLongestFrame, 0);
    if (frames < 0) {
      return false;
    }
    for (int frame = 0; frame < frames; ++frame) {
      const auto *samples = buffer_.data() + static_cast<size_t>(frame) * channelsIn_;
      into.push_back(samples[0]);
      if (channels == 2) {
        into.push_back(samples[right_]);
      }
    }
    return true;
  }

  void reset() override { opus_multistream_decoder_ctl(decoder_, OPUS_RESET_STATE); }

private:
  // 120 ms at 48 kHz, the longest an Opus packet holds.
  static constexpr int kLongestFrame = 5760;
  OpusMSDecoder *decoder_ = nullptr;
  uint32_t channelsIn_ = 0, right_ = 1;
  std::vector<opus_int16> buffer_ = std::vector<opus_int16>(kLongestFrame * 8);
};
} // namespace

std::unique_ptr<AudioDecoder> openAudio(const Track &track) {
  if (track.video) {
    return nullptr;
  }
  if (track.codec == Codec::kAac) {
    auto decoder = std::make_unique<Aac>();
    return decoder->open(track) ? std::move(decoder) : nullptr;
  }
  if (track.codec == Codec::kOpus) {
    auto decoder = std::make_unique<Opus>();
    return decoder->open(track) ? std::move(decoder) : nullptr;
  }
  return nullptr;
}
} // namespace desktop::media
