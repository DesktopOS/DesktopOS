#include "decoders.h"
#include <aacdecoder_lib.h>
#include <algorithm>
#include <cmath>
#include <media/media.h>
#include <opus_multistream.h>
#include <string>
#include <vorbis/codec.h>

// Decoding sound: AAC with Fraunhofer's FDK AAC, Opus with libopus and Vorbis with libvorbis. Each
// gives one or two channels, mixing or choosing a stream's front left and right where it has more.
// See library/media/README.md#decoders.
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

// Vorbis, configured by its three header packets, which Matroska keeps in one, laced as Xiph laces
// Ogg's: how many follow less one, the length of each but the last in bytes of 255 and a byte
// less, then the packets.
class Vorbis : public AudioDecoder {
public:
  bool open(const Track &track) {
    const auto &laced = track.config;
    if (laced.size() < 3 || laced[0] != 2) {
      return false;
    }
    size_t at = 1;
    size_t sizes[3] = {};
    for (int packet = 0; packet < 2; ++packet) {
      while (at < laced.size() && laced[at] == 255) {
        sizes[packet] += 255;
        ++at;
      }
      if (at >= laced.size()) {
        return false;
      }
      sizes[packet] += laced[at++];
    }
    if (sizes[0] + sizes[1] > laced.size() - at) {
      return false;
    }
    sizes[2] = laced.size() - at - sizes[0] - sizes[1];
    vorbis_info_init(&information_);
    vorbis_comment_init(&comment_);
    headers_ = true;
    auto *bytes = const_cast<unsigned char *>(laced.data() + at);
    for (int packet = 0; packet < 3; ++packet) {
      ogg_packet header{};
      header.packet = bytes;
      header.bytes = static_cast<long>(sizes[packet]);
      header.b_o_s = packet == 0;
      header.packetno = packet;
      if (vorbis_synthesis_headerin(&information_, &comment_, &header) != 0) {
        return false;
      }
      bytes += sizes[packet];
    }
    if (vorbis_synthesis_init(&dsp_, &information_) != 0) {
      return false;
    }
    if (vorbis_block_init(&dsp_, &block_) != 0) {
      vorbis_dsp_clear(&dsp_);
      return false;
    }
    synthesizing_ = true;
    channelsIn_ = static_cast<uint32_t>(std::max(information_.channels, 0));
    if (channelsIn_ == 0 || information_.rate <= 0) {
      return false;
    }
    rate = static_cast<uint32_t>(information_.rate);
    channels = std::min(channelsIn_, 2u);
    delay = track.delay;
    // Vorbis's channel order: the front right is the third channel of three and of five or more.
    right_ = channelsIn_ == 3 || channelsIn_ >= 5 ? 2 : 1;
    return true;
  }

  ~Vorbis() override {
    if (synthesizing_) {
      vorbis_block_clear(&block_);
      vorbis_dsp_clear(&dsp_);
    }
    if (headers_) {
      vorbis_comment_clear(&comment_);
      vorbis_info_clear(&information_);
    }
  }

  bool decode(const Packet &packet, std::vector<int16_t> &into) override {
    ogg_packet coded{};
    coded.packet = const_cast<unsigned char *>(packet.data.data());
    coded.bytes = static_cast<long>(packet.data.size());
    coded.packetno = packets_++;
    coded.granulepos = -1;
    if (vorbis_synthesis(&block_, &coded) != 0 || vorbis_synthesis_blockin(&dsp_, &block_) != 0) {
      return false;
    }
    float **samples = nullptr;
    int frames = 0;
    while ((frames = vorbis_synthesis_pcmout(&dsp_, &samples)) > 0) {
      for (int frame = 0; frame < frames; ++frame) {
        into.push_back(sample(samples[0][frame]));
        if (channels == 2) {
          into.push_back(sample(samples[right_][frame]));
        }
      }
      vorbis_synthesis_read(&dsp_, frames);
    }
    return true;
  }

  void reset() override { vorbis_synthesis_restart(&dsp_); }

private:
  static int16_t sample(float value) {
    return static_cast<int16_t>(std::lround(std::clamp(value, -1.0f, 1.0f) * 32767.0f));
  }

  vorbis_info information_{};
  vorbis_comment comment_{};
  vorbis_dsp_state dsp_{};
  vorbis_block block_{};
  bool headers_ = false, synthesizing_ = false;
  uint32_t channelsIn_ = 0, right_ = 1;
  int64_t packets_ = 3;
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
  if (track.codec == Codec::kVorbis) {
    auto decoder = std::make_unique<Vorbis>();
    return decoder->open(track) ? std::move(decoder) : nullptr;
  }
  return openSmallAudio(track);
}
} // namespace desktop::media
