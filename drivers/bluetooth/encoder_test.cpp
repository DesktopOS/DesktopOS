/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth audio's encoders, against decoders
 *   Desktop Drivers
 **********************************************************/
#include "encoder.h"
#include "libsbc.h"

#include <aacdecoder_lib.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <random>

using namespace desktop::bluetooth;
using avdtp::Aac;
using avdtp::Bytes;
using avdtp::Format;
using avdtp::Rtp;
using avdtp::Sbc;

namespace {
int failures = 0;

void check(bool passed, const char *what) {
  if (!passed) {
    fprintf(stderr, "FAILED: %s\n", what);
    ++failures;
  }
}

using Samples = std::vector<int16_t>;

Samples tone(size_t frames, double amplitude = 12000) {
  Samples samples(2 * frames);
  for (size_t at = 0; at < frames; ++at) {
    for (unsigned channel = 0; channel < 2; ++channel) {
      auto turn = 2 * std::numbers::pi * (channel ? 1000.0 : 440.0) / avdtp::kRate;
      samples[2 * at + channel] =
          static_cast<int16_t>(amplitude * std::sin(turn * static_cast<double>(at)));
    }
  }
  return samples;
}

double loudest(std::span<const int16_t> samples) {
  double most = 0;
  for (auto sample : samples) {
    most = std::max(most, std::abs(static_cast<double>(sample)));
  }
  return most;
}

// What a sink makes of packets, checking what their headers say.
Samples decoded(const Format &format, const std::vector<Bytes> &packets) {
  Samples heard;
  sbc_t sbc;
  sbc_reset(&sbc);
  auto aac = aacDecoder_Open(TT_MP4_LATM_MCP1, 1);
  // Its limiter and its concealment of lost frames would each hold the sound back further.
  check((aacDecoder_SetParam(aac, AAC_PCM_LIMITER_ENABLE, 0) == AAC_DEC_OK) &&
            (aacDecoder_SetParam(aac, AAC_CONCEAL_METHOD, 1) == AAC_DEC_OK),
        "the decoder is set");
  auto said = [](const Bytes &packet, size_t at, size_t bytes) {
    uint32_t value = 0;
    for (size_t byte = 0; byte < bytes; ++byte) {
      value = (value << 8) | packet[at + byte];
    }
    return value;
  };
  for (size_t index = 0; index < packets.size(); ++index) {
    auto packet = packets[index];
    auto marked = std::holds_alternative<Aac>(format);
    check((packet[0] == 0x80) && (packet[1] == (marked ? 0xe0 : 0x60)) && (said(packet, 8, 4) == 1),
          "a packet has its header");
    check(said(packet, 2, 2) == said(packets[0], 2, 2) + index, "packets are numbered");
    check(said(packet, 4, 4) == said(packets[0], 4, 4) + heard.size() / 2, "and timed");
    if (marked) {
      auto *bytes = packet.data() + Rtp::kHeader;
      auto size = static_cast<UINT>(packet.size() - Rtp::kHeader), left = size;
      Samples block(2 * Aac::kFrameSamples);
      check((aacDecoder_Fill(aac, &bytes, &size, &left) == AAC_DEC_OK) && !left &&
                (aacDecoder_DecodeFrame(aac, block.data(), static_cast<INT>(block.size()), 0) ==
                 AAC_DEC_OK),
            "a frame decodes");
      auto *stream = aacDecoder_GetStreamInfo(aac);
      check(stream && (stream->sampleRate == 48000) && (stream->numChannels == 2) &&
                (stream->frameSize == Aac::kFrameSamples) && (stream->aot == AOT_AAC_LC),
            "it is AAC-LC, 48 kHz and stereo");
      heard.insert(heard.end(), block.begin(), block.end());
    } else {
      auto size = std::get<Sbc>(format).frameSize();
      check(packet.size() == Rtp::kHeader + 1 + packet[Rtp::kHeader] * size,
            "a packet says how many frames it holds");
      for (auto at = Rtp::kHeader + 1; at < packet.size(); at += size) {
        Samples block(2 * Sbc::kFrameSamples);
        sbc_frame described{};
        check(!sbc_decode(&sbc, packet.data() + at, static_cast<unsigned>(size), &described,
                          block.data(), 2, block.data() + 1, 2) &&
                  (described.mode == SBC_MODE_JOINT_STEREO) &&
                  (described.bitpool == std::get<Sbc>(format).bitpool),
              "a frame decodes");
        heard.insert(heard.end(), block.begin(), block.end());
      }
    }
  }
  aacDecoder_Close(aac);
  return heard;
}

void sound(const Format &format, double leastRatio) {
  constexpr size_t kMost = 1017;
  auto encoder = Encoder::create(format, kMost);
  if (!encoder) {
    check(false, "the encoder starts");
    return;
  }
  std::vector<Bytes> packets;
  auto send = [&](Bytes packet) {
    check(packet.size() <= kMost, "a packet fits");
    packets.push_back(std::move(packet));
  };

  // Given in periods that are no multiple of a frame, and ended inside one.
  auto played = tone(48'200);
  for (size_t at = 0; at < played.size(); at += 2 * 441) {
    encoder->encode(std::span(played).subspan(at, std::min<size_t>(2 * 441, played.size() - at)),
                    send);
  }
  check(packets.size() == played.size() / 2 / encoder->packetFrames(), "each packet leaves full");
  encoder->finish(send);
  auto heard = decoded(format, packets);
  auto delay = encoder->delay();
  check(heard.size() / 2 >= played.size() / 2 + delay, "all of it leaves once it is finished");
  if (heard.size() / 2 < played.size() / 2 + delay) {
    return;
  }

  // Against the tone at the delay that fits it best, from where the codec has settled to the end.
  double best = -100;
  unsigned late = 0;
  for (unsigned lag = delay > 40 ? delay - 40 : 0; lag < delay + 40; ++lag) {
    double error = 0, power = 0;
    for (size_t at = 2000; at < played.size() - 400; ++at) {
      double sent = played[at];
      error += std::pow(heard[at + size_t{2} * lag] - sent, 2);
      power += sent * sent;
    }
    if (auto ratio = 10 * std::log10(power / error); ratio > best) {
      best = ratio;
      late = lag;
    }
  }
  printf("%s: %.1f dB of signal to noise, %u samples late\n", encoder->describe().c_str(), best,
         late);
  check(best > leastRatio, "the tone survives the codec");
  check(late == delay, "the codec's delay is what it says");

  // Nothing is left to finish, and what was left when it was started over is not heard.
  auto count = packets.size();
  encoder->finish(send);
  check(packets.size() == count, "nothing is finished twice");
  encoder->encode(std::span(played).first(2 * 5000), send);
  encoder->reset();
  packets.clear();
  encoder->encode(Samples(2 * 9000), send);
  check(!packets.empty() && (loudest(decoded(format, packets)) < 4), "starting over is silent");
}

// What is hardest to encode fits its packet, at every length one may have.
void fits() {
  std::mt19937 random(1);
  std::uniform_int_distribution<int> any(-32768, 32767);
  for (size_t most : {672u, 800u, 895u, 1017u}) {
    auto encoder = Encoder::create(Aac{}, most);
    check(encoder != nullptr, "AAC fits the packet");
    size_t longest = 0, packets = 0;
    auto send = [&](Bytes packet) {
      longest = std::max(longest, packet.size());
      ++packets;
    };
    for (unsigned second = 0; encoder && (second < 4); ++second) {
      // Easy sound first, which leaves the most for what follows.
      Samples samples(2 * 24'000);
      encoder->encode(samples, send);
      for (auto &sample : samples) {
        sample = static_cast<int16_t>(any(random));
      }
      encoder->encode(samples, send);
    }
    printf("at most %zu bytes to a packet: %s, the longest %zu\n", most,
           encoder ? encoder->describe().c_str() : "none", longest);
    check((longest <= most) && (packets == 4 * 48'000 / Aac::kFrameSamples), "every frame fits");
  }
  check(!Encoder::create(Aac{}, 20) && !Encoder::create(Sbc{}, 100), "too short a packet does not");
}
} // namespace

int main() {
  sound(Sbc{}, 30);
  sound(Aac{}, 30);
  sound(Aac{.bitRate = 128'000}, 30);
  fits();
  if (!failures) {
    printf("bluetooth audio encoders: all passed\n");
  }
  return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
