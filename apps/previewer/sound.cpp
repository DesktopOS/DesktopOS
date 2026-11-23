/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Recordings for a preview: decoding, tags and playing
 *   Desktop Applications
 **********************************************************/
// dr_libs' decoders, whose implementations the media engine compiles (library/media/dr_libs.cpp).
#define DR_WAV_NO_STDIO
#define DR_FLAC_NO_STDIO
#define DR_MP3_NO_STDIO
#include <dr_flac.h>
#include <dr_mp3.h>
#include <dr_wav.h>

#include "include/codec/SkCodec.h"
#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkImage.h"
#include "include/core/SkSurface.h"
#include <algorithm>
#include <atomic>
#include <audio/volume.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cctype>
#include <cmath>
#include <cstring>
#include <deque>
#include <opusfile.h>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <vorbis/vorbisfile.h>

#include "previewer.h"

// A recording is shown as what its tags say of it, with the picture it carries, and played by the
// helper itself through the audio service, so that its samples never reach the program showing the
// preview. See library/ui/files.md#recordings.
namespace desktop::ui::files::previewer {
namespace {

// The most frames a decoder gives at a time, which is also the most the helper hands the audio
// service in one buffer.
constexpr size_t kChunk = 1024;

// How often, as the recording plays, the program hears where it has got to.
constexpr uint64_t kReportEvery = 250; // milliseconds

// The most a position grows between buffers the audio service takes: a little more than a buffer
// of kChunk frames at the lowest rate played lasts, so a stalled service holds a film's clock.
constexpr int64_t kBetweenBuffers = 150000; // microseconds

// A cover picture's longest side, in logical units.
constexpr float kCoverSide = 200;

std::string lowered(std::string_view text) {
  std::string result(text);
  for (auto &character : result) {
    character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
  }
  return result;
}

uint32_t bigEndian32(const uint8_t *bytes) {
  return (uint32_t(bytes[0]) << 24) | (uint32_t(bytes[1]) << 16) | (uint32_t(bytes[2]) << 8) |
         bytes[3];
}

// A FLAC picture block, as FLAC files hold one and Vorbis comments carry one in base64: the picture
// it holds, if it is a front cover or any picture before one has been found.
void takePicture(const uint8_t *block, size_t size, Tags &tags) {
  size_t at = 0;
  auto field = [&](uint32_t &value) {
    if (at + 4 > size) {
      return false;
    }
    value = bigEndian32(block + at);
    at += 4;
    return true;
  };
  uint32_t type = 0, length = 0, ignored = 0;
  if (!field(type) || !field(length) || length > size - at) {
    return;
  }
  at += length;
  if (!field(length) || length > size - at) {
    return;
  }
  at += length;
  for (int skipped = 0; skipped < 4; ++skipped) {
    if (!field(ignored)) {
      return;
    }
  }
  if (!field(length) || length > size - at) {
    return;
  }
  // Type 3 is the front cover.
  if (tags.picture.empty() || type == 3) {
    tags.picture.assign(block + at, block + at + length);
  }
}

std::vector<uint8_t> fromBase64(std::string_view text) {
  std::vector<uint8_t> bytes;
  uint32_t bits = 0;
  int count = 0;
  for (char character : text) {
    int value = -1;
    if (character >= 'A' && character <= 'Z') {
      value = character - 'A';
    } else if (character >= 'a' && character <= 'z') {
      value = character - 'a' + 26;
    } else if (character >= '0' && character <= '9') {
      value = character - '0' + 52;
    } else if (character == '+') {
      value = 62;
    } else if (character == '/') {
      value = 63;
    } else {
      continue;
    }
    bits = (bits << 6) | static_cast<uint32_t>(value);
    if ((count += 6) >= 8) {
      count -= 8;
      bytes.push_back(static_cast<uint8_t>(bits >> count));
    }
  }
  return bytes;
}

// One "NAME=value" Vorbis comment, as Vorbis, Opus and FLAC files carry their tags.
void takeComment(std::string_view comment, Tags &tags) {
  auto equals = comment.find('=');
  if (equals == std::string_view::npos) {
    return;
  }
  auto name = lowered(comment.substr(0, equals));
  auto value = comment.substr(equals + 1);
  if (name == "title" && tags.title.empty()) {
    tags.title = value;
  } else if (name == "artist" && tags.artist.empty()) {
    tags.artist = value;
  } else if (name == "album" && tags.album.empty()) {
    tags.album = value;
  } else if (name == "metadata_block_picture") {
    auto block = fromBase64(value);
    takePicture(block.data(), block.size(), tags);
  }
}

// Text in an ID3v2 frame, after its encoding byte: Latin-1, UTF-16 with a byte order mark, UTF-16
// big-endian, or UTF-8. Stops at the first NUL.
std::string id3Text(const uint8_t *bytes, size_t size) {
  if (size == 0) {
    return {};
  }
  auto encoding = bytes[0];
  ++bytes;
  --size;
  std::string text;
  auto put = [&text](char32_t character) {
    if (character < 0x80) {
      text.push_back(static_cast<char>(character));
    } else if (character < 0x800) {
      text.push_back(static_cast<char>(0xc0 | (character >> 6)));
      text.push_back(static_cast<char>(0x80 | (character & 0x3f)));
    } else if (character < 0x10000) {
      text.push_back(static_cast<char>(0xe0 | (character >> 12)));
      text.push_back(static_cast<char>(0x80 | ((character >> 6) & 0x3f)));
      text.push_back(static_cast<char>(0x80 | (character & 0x3f)));
    } else {
      text.push_back(static_cast<char>(0xf0 | (character >> 18)));
      text.push_back(static_cast<char>(0x80 | ((character >> 12) & 0x3f)));
      text.push_back(static_cast<char>(0x80 | ((character >> 6) & 0x3f)));
      text.push_back(static_cast<char>(0x80 | (character & 0x3f)));
    }
  };
  if (encoding == 0 || encoding == 3) {
    for (size_t at = 0; at < size && bytes[at]; ++at) {
      if (encoding == 3) {
        text.push_back(static_cast<char>(bytes[at]));
      } else {
        put(bytes[at]);
      }
    }
    return text;
  }
  auto big = encoding == 2;
  size_t at = 0;
  if (encoding == 1 && size >= 2) {
    big = bytes[0] == 0xfe && bytes[1] == 0xff;
    at = 2;
  }
  for (; at + 1 < size; at += 2) {
    char32_t unit = big ? (bytes[at] << 8) | bytes[at + 1] : (bytes[at + 1] << 8) | bytes[at];
    if (unit == 0) {
      break;
    }
    if (unit >= 0xd800 && unit < 0xdc00 && at + 3 < size) {
      char32_t low =
          big ? (bytes[at + 2] << 8) | bytes[at + 3] : (bytes[at + 3] << 8) | bytes[at + 2];
      if (low >= 0xdc00 && low < 0xe000) {
        put(0x10000 + ((unit - 0xd800) << 10) + (low - 0xdc00));
        at += 2;
        continue;
      }
    }
    put(unit >= 0xd800 && unit < 0xe000 ? 0xfffd : unit);
  }
  return text;
}

// The ID3v2 tag an MP3 file begins with: its title, artist, album and front cover. Versions 2.3
// and 2.4; a tag whose frames are unsynchronized is skipped.
void readId3(const uint8_t *bytes, size_t size, Tags &tags) {
  if (size < 10 || std::memcmp(bytes, "ID3", 3) != 0 || (bytes[3] != 3 && bytes[3] != 4)) {
    return;
  }
  auto version = bytes[3];
  auto flags = bytes[5];
  auto syncsafe = [](const uint8_t *at) {
    return (uint32_t(at[0] & 0x7f) << 21) | (uint32_t(at[1] & 0x7f) << 14) |
           (uint32_t(at[2] & 0x7f) << 7) | (at[3] & 0x7f);
  };
  size_t end = std::min<size_t>(size, 10 + syncsafe(bytes + 6));
  if (flags & 0x80) {
    return;
  }
  size_t at = 10;
  if (flags & 0x40) {
    // An extended header, whose size is counted differently by each version.
    if (at + 4 > end) {
      return;
    }
    at += version == 4 ? syncsafe(bytes + at) : bigEndian32(bytes + at) + 4;
  }
  while (at + 10 <= end && bytes[at] != 0) {
    std::string_view id(reinterpret_cast<const char *>(bytes + at), 4);
    size_t length = version == 4 ? syncsafe(bytes + at + 4) : bigEndian32(bytes + at + 4);
    at += 10;
    if (length > end - at) {
      break;
    }
    const auto *frame = bytes + at;
    if (id == "TIT2" && tags.title.empty()) {
      tags.title = id3Text(frame, length);
    } else if (id == "TPE1" && tags.artist.empty()) {
      tags.artist = id3Text(frame, length);
    } else if (id == "TALB" && tags.album.empty()) {
      tags.album = id3Text(frame, length);
    } else if (id == "APIC" && length > 1) {
      // Encoding, a NUL-ended MIME type, the picture's type, a description ended by a NUL in the
      // encoding, and the picture.
      auto encoding = frame[0];
      size_t offset = 1;
      while (offset < length && frame[offset]) {
        ++offset;
      }
      ++offset;
      if (offset < length) {
        auto type = frame[offset++];
        auto wide = encoding == 1 || encoding == 2;
        while (offset < length) {
          if (wide && offset + 1 < length && !frame[offset] && !frame[offset + 1]) {
            offset += 2;
            break;
          }
          if (!wide && !frame[offset]) {
            ++offset;
            break;
          }
          offset += wide ? 2 : 1;
        }
        if (offset < length && (tags.picture.empty() || type == 3)) {
          tags.picture.assign(frame + offset, frame + length);
        }
      }
    }
    at += length;
  }
}

// Interleaved 16-bit samples of a format's own channel count, of which the first two are given, or
// the one.
class Narrowing {
protected:
  void narrow(const int16_t *from, uint32_t channels, size_t frames, int16_t *into,
              uint32_t given) {
    for (size_t frame = 0; frame < frames; ++frame) {
      for (uint32_t channel = 0; channel < given; ++channel) {
        into[frame * given + channel] = from[frame * channels + channel];
      }
    }
  }
  std::vector<int16_t> wide_;
};

class WavDecoder : public Decoder, Narrowing {
public:
  ~WavDecoder() override {
    if (open_) {
      drwav_uninit(&wav_);
    }
  }
  bool open(const SkData &contents, Tags &tags) {
    open_ = drwav_init_memory_with_metadata(&wav_, contents.data(), contents.size(), 0, nullptr);
    if (!open_ || wav_.channels == 0) {
      return false;
    }
    for (drwav_uint32 index = 0; index < wav_.metadataCount; ++index) {
      const auto &entry = wav_.pMetadata[index];
      std::string *into = entry.type == drwav_metadata_type_list_info_title    ? &tags.title
                          : entry.type == drwav_metadata_type_list_info_artist ? &tags.artist
                          : entry.type == drwav_metadata_type_list_info_album  ? &tags.album
                                                                               : nullptr;
      // The entry's data is a union, so its text is read only once its type says it is text.
      if (into && entry.data.infoText.pString) {
        into->assign(entry.data.infoText.pString, entry.data.infoText.stringLength);
      }
    }
    rate = wav_.sampleRate;
    channels = std::min<uint32_t>(wav_.channels, 2);
    frames = wav_.totalPCMFrameCount;
    format = wav_.container == drwav_container_aiff ? "AIFF" : "WAV";
    return true;
  }
  size_t read(int16_t *into, size_t count) override {
    wide_.resize(count * wav_.channels);
    auto got = drwav_read_pcm_frames_s16(&wav_, count, wide_.data());
    narrow(wide_.data(), wav_.channels, got, into, channels);
    return got;
  }
  bool seek(uint64_t frame) override { return drwav_seek_to_pcm_frame(&wav_, frame); }

private:
  drwav wav_{};
  bool open_ = false;
};

class FlacDecoder : public Decoder, Narrowing {
public:
  ~FlacDecoder() override {
    if (flac_) {
      drflac_close(flac_);
    }
  }
  bool open(const SkData &contents, Tags &tags) {
    flac_ = drflac_open_memory_with_metadata(
        contents.data(), contents.size(),
        [](void *user, drflac_metadata *metadata) {
          auto &tags = *static_cast<Tags *>(user);
          if (metadata->type == DRFLAC_METADATA_BLOCK_TYPE_VORBIS_COMMENT) {
            drflac_vorbis_comment_iterator comments;
            drflac_init_vorbis_comment_iterator(&comments,
                                                metadata->data.vorbis_comment.commentCount,
                                                metadata->data.vorbis_comment.pComments);
            drflac_uint32 length = 0;
            while (const char *comment = drflac_next_vorbis_comment(&comments, &length)) {
              takeComment(std::string_view(comment, length), tags);
            }
          } else if (metadata->type == DRFLAC_METADATA_BLOCK_TYPE_PICTURE &&
                     metadata->data.picture.pPictureData &&
                     (tags.picture.empty() || metadata->data.picture.type == 3)) {
            const auto &picture = metadata->data.picture;
            tags.picture.assign(picture.pPictureData,
                                picture.pPictureData + picture.pictureDataSize);
          }
        },
        &tags, nullptr);
    if (!flac_ || flac_->channels == 0) {
      return false;
    }
    rate = flac_->sampleRate;
    channels = std::min<uint32_t>(flac_->channels, 2);
    frames = flac_->totalPCMFrameCount;
    format = "FLAC";
    return true;
  }
  size_t read(int16_t *into, size_t count) override {
    wide_.resize(count * flac_->channels);
    auto got = drflac_read_pcm_frames_s16(flac_, count, wide_.data());
    narrow(wide_.data(), flac_->channels, got, into, channels);
    return got;
  }
  bool seek(uint64_t frame) override { return drflac_seek_to_pcm_frame(flac_, frame); }

private:
  drflac *flac_ = nullptr;
};

class Mp3Decoder : public Decoder, Narrowing {
public:
  ~Mp3Decoder() override {
    if (open_) {
      drmp3_uninit(&mp3_);
    }
  }
  bool open(const SkData &contents, Tags &tags) {
    open_ = drmp3_init_memory(&mp3_, contents.data(), contents.size(), nullptr);
    if (!open_ || mp3_.channels == 0) {
      return false;
    }
    readId3(static_cast<const uint8_t *>(contents.data()), contents.size(), tags);
    rate = mp3_.sampleRate;
    channels = std::min<uint32_t>(mp3_.channels, 2);
    frames = drmp3_get_pcm_frame_count(&mp3_);
    format = "MP3";
    return frames > 0;
  }
  size_t read(int16_t *into, size_t count) override {
    wide_.resize(count * mp3_.channels);
    auto got = drmp3_read_pcm_frames_s16(&mp3_, count, wide_.data());
    narrow(wide_.data(), mp3_.channels, got, into, channels);
    return got;
  }
  bool seek(uint64_t frame) override { return drmp3_seek_to_pcm_frame(&mp3_, frame); }

private:
  drmp3 mp3_{};
  bool open_ = false;
};

// Vorbis in Ogg, read through libvorbisfile from the contents in memory.
class VorbisDecoder : public Decoder, Narrowing {
public:
  ~VorbisDecoder() override {
    if (open_) {
      ov_clear(&file_);
    }
  }
  bool open(const SkData &contents, Tags &tags) {
    contents_ = &contents;
    ov_callbacks callbacks{
        [](void *into, size_t size, size_t count, void *source) -> size_t {
          auto *self = static_cast<VorbisDecoder *>(source);
          auto wanted = size * count;
          auto left = self->contents_->size() - self->at_;
          auto given = std::min(wanted, left);
          std::memcpy(into, self->contents_->bytes() + self->at_, given);
          self->at_ += given;
          return size ? given / size : 0;
        },
        [](void *source, ogg_int64_t offset, int whence) -> int {
          auto *self = static_cast<VorbisDecoder *>(source);
          int64_t base = whence == SEEK_SET   ? 0
                         : whence == SEEK_CUR ? static_cast<int64_t>(self->at_)
                                              : static_cast<int64_t>(self->contents_->size());
          auto to = base + offset;
          if (to < 0 || to > static_cast<int64_t>(self->contents_->size())) {
            return -1;
          }
          self->at_ = static_cast<size_t>(to);
          return 0;
        },
        nullptr,
        [](void *source) -> long {
          return static_cast<long>(static_cast<VorbisDecoder *>(source)->at_);
        },
    };
    open_ = ov_open_callbacks(this, &file_, nullptr, 0, callbacks) == 0;
    if (!open_) {
      return false;
    }
    auto *info = ov_info(&file_, -1);
    if (!info || info->channels <= 0) {
      return false;
    }
    if (auto *comment = ov_comment(&file_, -1)) {
      for (int index = 0; index < comment->comments; ++index) {
        takeComment(std::string_view(comment->user_comments[index],
                                     static_cast<size_t>(comment->comment_lengths[index])),
                    tags);
      }
    }
    native_ = static_cast<uint32_t>(info->channels);
    rate = static_cast<uint32_t>(info->rate);
    channels = std::min<uint32_t>(native_, 2);
    auto total = ov_pcm_total(&file_, -1);
    frames = total > 0 ? static_cast<uint64_t>(total) : 0;
    format = "Ogg Vorbis";
    return true;
  }
  size_t read(int16_t *into, size_t count) override {
    wide_.resize(count * native_);
    size_t got = 0;
    // ov_read gives at most one packet's worth at a time, and 0 at the end.
    while (got < count) {
      int section = 0;
      auto bytes = ov_read(&file_, reinterpret_cast<char *>(wide_.data() + got * native_),
                           static_cast<int>((count - got) * native_ * 2), 0, 2, 1, &section);
      if (bytes == OV_HOLE) {
        continue;
      }
      if (bytes <= 0) {
        break;
      }
      got += static_cast<size_t>(bytes) / (2 * native_);
    }
    narrow(wide_.data(), native_, got, into, channels);
    return got;
  }
  bool seek(uint64_t frame) override {
    return ov_pcm_seek(&file_, static_cast<ogg_int64_t>(frame)) == 0;
  }

private:
  const SkData *contents_ = nullptr;
  size_t at_ = 0;
  OggVorbis_File file_{};
  bool open_ = false;
  uint32_t native_ = 0;
};

// Opus in Ogg, read through opusfile, always as stereo at 48 kHz, as Opus decodes.
class OpusDecoder : public Decoder {
public:
  ~OpusDecoder() override {
    if (file_) {
      op_free(file_);
    }
  }
  bool open(const SkData &contents, Tags &tags) {
    int error = 0;
    file_ = op_open_memory(contents.bytes(), contents.size(), &error);
    if (!file_) {
      return false;
    }
    if (const auto *opusTags = op_tags(file_, -1)) {
      for (int index = 0; index < opusTags->comments; ++index) {
        auto comment = std::string_view(opusTags->user_comments[index],
                                        static_cast<size_t>(opusTags->comment_lengths[index]));
        if (lowered(comment.substr(0, 23)) == "metadata_block_picture=") {
          OpusPictureTag picture;
          opus_picture_tag_init(&picture);
          std::string whole(comment);
          if (opus_picture_tag_parse(&picture, whole.c_str()) == 0 &&
              picture.format != OP_PIC_FORMAT_URL && picture.data &&
              (tags.picture.empty() || picture.type == 3)) {
            tags.picture.assign(picture.data, picture.data + picture.data_length);
          }
          opus_picture_tag_clear(&picture);
        } else {
          takeComment(comment, tags);
        }
      }
    }
    rate = 48000;
    channels = 2;
    auto total = op_pcm_total(file_, -1);
    frames = total > 0 ? static_cast<uint64_t>(total) : 0;
    format = "Opus";
    return true;
  }
  size_t read(int16_t *into, size_t count) override {
    size_t got = 0;
    while (got < count) {
      auto read = op_read_stereo(file_, into + got * 2, static_cast<int>((count - got) * 2));
      if (read == OP_HOLE) {
        continue;
      }
      if (read <= 0) {
        break;
      }
      got += static_cast<size_t>(read);
    }
    return got;
  }
  bool seek(uint64_t frame) override {
    return op_pcm_seek(file_, static_cast<ogg_int64_t>(frame)) == 0;
  }

private:
  OggOpusFile *file_ = nullptr;
};

template <typename Kind> std::unique_ptr<Decoder> attempt(const SkData &contents, Tags &tags) {
  auto decoder = std::make_unique<Kind>();
  if (!decoder->open(contents, tags)) {
    tags = Tags();
    return nullptr;
  }
  return decoder;
}

// Whether an MP3 frame header begins at `at`: the sync bits, a layer, and a bit rate and sample
// rate that are not reserved.
bool mp3Frame(const uint8_t *at) {
  return at[0] == 0xff && (at[1] & 0xe0) == 0xe0 && (at[1] & 0x06) != 0 && (at[2] & 0xf0) != 0xf0 &&
         (at[2] & 0x0c) != 0x0c;
}
} // namespace

std::unique_ptr<Decoder> openSound(const SkData &contents, Tags &tags) {
  const auto *bytes = contents.bytes();
  auto size = contents.size();
  if (size < 12) {
    return nullptr;
  }
  if ((std::memcmp(bytes, "RIFF", 4) == 0 && std::memcmp(bytes + 8, "WAVE", 4) == 0) ||
      std::memcmp(bytes, "RF64", 4) == 0 ||
      (std::memcmp(bytes, "FORM", 4) == 0 &&
       (std::memcmp(bytes + 8, "AIFF", 4) == 0 || std::memcmp(bytes + 8, "AIFC", 4) == 0))) {
    return attempt<WavDecoder>(contents, tags);
  }
  if (std::memcmp(bytes, "fLaC", 4) == 0) {
    return attempt<FlacDecoder>(contents, tags);
  }
  if (std::memcmp(bytes, "OggS", 4) == 0) {
    if (auto opus = attempt<OpusDecoder>(contents, tags)) {
      return opus;
    }
    return attempt<VorbisDecoder>(contents, tags);
  }
  // An MP3 begins with its ID3v2 tag or a frame; anything else that happens to hold a frame's
  // sync bits somewhere is not taken for one.
  size_t start = 0;
  if (std::memcmp(bytes, "ID3", 3) == 0) {
    start = 10 + ((size_t(bytes[6] & 0x7f) << 21) | (size_t(bytes[7] & 0x7f) << 14) |
                  (size_t(bytes[8] & 0x7f) << 7) | (bytes[9] & 0x7f));
    if (bytes[5] & 0x10) {
      start += 10; // A footer.
    }
  }
  if (start + 4 <= size && mp3Frame(bytes + start)) {
    return attempt<Mp3Decoder>(contents, tags);
  }
  return nullptr;
}

bool drawCover(const std::vector<uint8_t> &picture, const Asked &asked, SkImageInfo &given,
               Pages &pages) {
  auto codec = SkCodec::MakeFromData(SkData::MakeWithCopy(picture.data(), picture.size()));
  if (!codec) {
    return false;
  }
  auto size = codec->dimensions();
  auto origin = codec->getOrigin();
  auto turned = SkEncodedOriginSwapsWidthHeight(origin);
  auto upright = turned ? SkISize{size.height(), size.width()} : size;
  if (upright.isEmpty() ||
      static_cast<uint64_t>(size.width()) * static_cast<uint64_t>(size.height()) > kLargestPixels) {
    return false;
  }
  auto side = std::min({kCoverSide * asked.scale, static_cast<float>(asked.width),
                        static_cast<float>(asked.height)});
  auto shrink =
      std::min(1.0f, side / static_cast<float>(std::max(upright.width(), upright.height())));
  auto across = std::max(1, static_cast<int>(std::lround(upright.width() * shrink)));
  auto down = std::max(1, static_cast<int>(std::lround(upright.height() * shrink)));
  SkBitmap whole;
  if (!whole.tryAllocPixels(
          SkImageInfo::MakeN32Premul(size.width(), size.height(), SkColorSpace::MakeSRGB()))) {
    return false;
  }
  auto result = codec->getPixels(whole.pixmap());
  if (result != SkCodec::kSuccess && result != SkCodec::kIncompleteInput &&
      result != SkCodec::kErrorInInput) {
    return false;
  }
  given = SkImageInfo::MakeN32Premul(across, down, SkColorSpace::MakeSRGB());
  if (!pages.make(given.computeMinByteSize())) {
    return false;
  }
  auto surface =
      SkSurfaces::WrapPixels(given, reinterpret_cast<void *>(pages.address), given.minRowBytes());
  if (!surface) {
    return false;
  }
  auto *canvas = surface->getCanvas();
  canvas->clear(SK_ColorTRANSPARENT);
  canvas->concat(SkEncodedOriginToMatrix(origin, across, down));
  auto stored = turned ? SkISize{down, across} : SkISize{across, down};
  SkPaint copy;
  copy.setBlendMode(SkBlendMode::kSrc);
  canvas->drawImageRect(whole.asImage(), SkRect::Make(stored),
                        SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &copy);
  return true;
}

// Playing.

Player::Player(base::Executor &executor, std::unique_ptr<Decoder> decoder)
    : executor_(executor), decoder_(std::move(decoder)) {}

Player::~Player() { stop(); }

void Player::stop() {
  stopping_ = true;
  playing_ = false;
  if (transport_) {
    transport_->stop();
  }
}

uint64_t Player::milliseconds(uint64_t frames) const {
  return decoder_->rate ? frames * 1000 / decoder_->rate : 0;
}

std::optional<int64_t> Player::position() const {
  if (!playing_ || seeking_ || !decoder_->rate) {
    return std::nullopt;
  }
  auto taken = static_cast<int64_t>(played_ * 1000000 / decoder_->rate);
  if (taken_ == base::Deadline{}) {
    return taken;
  }
  // The buffers it takes are tens of milliseconds long; between them, time goes on.
  auto since =
      std::chrono::duration_cast<std::chrono::microseconds>(base::MonotonicClock::now() - taken_);
  return taken + std::clamp<int64_t>(since.count(), 0, kBetweenBuffers);
}

base::Async<bool> Player::connect() {
  if (transport_) {
    co_return true;
  }
  if (decoder_->rate < 8000 || decoder_->rate > 192000) {
    co_return false;
  }
  auto opened = co_await base::openService(executor_, "audio");
  if (!opened.ok() || stopping_) {
    co_return false;
  }
  auto transport = std::make_unique<base::rpc::Client>(executor_, opened.handles.service.take(),
                                                       rpc::Audio::kInterfaceId);
  transport->start();
  rpc::Audio::Client audio(*transport);
  auto configure = audio.configureRequest();
  configure.setSampleRate(decoder_->rate);
  configure.setChannels(decoder_->channels);
  auto configured = co_await configure.send();
  if (!configured.ok() || stopping_) {
    transport->stop();
    co_return false;
  }
  maxFrames_ =
      std::min<uint32_t>(static_cast<uint32_t>(kChunk), configured.results().getMaxFrames());
  depth_ = std::clamp<uint32_t>(configured.results().getQueueBuffers(), 1, 4);
  // As loud as it was asked to be before it connected; a stream starts at unity.
  if (gain_ != 65536) {
    auto volume = audio.volumeRequest();
    volume.setGain(gain_);
    (void)co_await volume.send();
    if (stopping_) {
      transport->stop();
      co_return false;
    }
  }
  pool_ = configured.handles.pages.take();
  try {
    auto size = pool_.size();
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
    poolBytes_ = reinterpret_cast<uint8_t *>(mapping_.map(
        pool_, size, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0, mapping_.start()));
    poolSize_ = size;
  } catch (const std::exception &) {
    transport->stop();
    co_return false;
  }
  transport_ = std::move(transport);
  co_return true;
}

base::Async<bool> Player::play() {
  if (playing_) {
    co_return true;
  }
  if (ended_) {
    seek(0);
  }
  if (!co_await connect()) {
    co_return false;
  }
  playing_ = true;
  ended_ = false;
  changed();
  if (!pumping_) {
    executor_.spawn(pump());
  }
  co_return true;
}

void Player::pause() {
  if (!playing_) {
    return;
  }
  playing_ = false;
  changed();
}

base::Async<bool> Player::volume(float percent) {
  gain_ = audio::gainOf(percent);
  if (!transport_ || stopping_) {
    co_return true;
  }
  rpc::Audio::Client audio(*transport_);
  auto request = audio.volumeRequest();
  request.setGain(gain_);
  auto response = co_await request.send();
  co_return response.ok();
}

void Player::seek(uint64_t milliseconds) {
  auto frame = decoder_->rate ? milliseconds * decoder_->rate / 1000 : 0;
  if (decoder_->frames) {
    frame = std::min(frame, decoder_->frames);
  }
  if (pumping_) {
    // Applied by the pump once what it has queued has played.
    seeking_ = frame;
  } else {
    decoder_->seek(frame);
    played_ = frame;
  }
  ended_ = false;
  shown_ = played_;
  changed();
}

// Keeps the audio service a few buffers ahead while playing, decoding a buffer at a time, and
// counts what it has played as each buffer is taken.
base::Task Player::pump() {
  pumping_ = true;
  struct Queued {
    rpc::Audio::SubmitSend send;
    uint64_t frames;
  };
  std::deque<Queued> queued;
  rpc::Audio::Client audio(*transport_);
  std::vector<int16_t> samples(kChunk * 2);
  auto finished = false;
  while (!stopping_) {
    // A seek waits for what was queued before it.
    if (seeking_ && queued.empty()) {
      decoder_->seek(*seeking_);
      played_ = *seeking_;
      seeking_.reset();
      finished = false;
    }
    while (playing_ && !finished && !seeking_ && queued.size() < depth_ && !stopping_) {
      auto acquired = co_await audio.acquireRequest().send();
      if (!acquired.ok() || stopping_) {
        break;
      }
      auto lease = acquired.results();
      auto capacity = std::min<uint32_t>(lease.getCapacityFrames(), maxFrames_);
      auto bytesPerFrame = decoder_->channels * 2u;
      if (lease.getOffset() > poolSize_ ||
          static_cast<uint64_t>(capacity) * bytesPerFrame > poolSize_ - lease.getOffset()) {
        break;
      }
      auto got = decoder_->read(samples.data(), capacity);
      if (got == 0) {
        auto discard = audio.discardRequest();
        discard.setBuffer(lease.getBuffer());
        discard.setLease(lease.getLease());
        (void)co_await discard.send();
        finished = true;
        break;
      }
      // Little-endian, as the service takes it, which this system's processors are.
      std::memcpy(poolBytes_ + lease.getOffset(), samples.data(), got * bytesPerFrame);
      std::atomic_thread_fence(std::memory_order_release);
      auto submit = audio.submitRequest();
      submit.setBuffer(lease.getBuffer());
      submit.setLease(lease.getLease());
      submit.setFrames(static_cast<uint32_t>(got));
      queued.push_back({submit.send(), got});
    }
    if (queued.empty()) {
      if (finished && playing_) {
        playing_ = false;
        ended_ = true;
        changed();
      }
      if (!seeking_) {
        break;
      }
      continue;
    }
    auto done = co_await queued.front().send;
    auto frames = queued.front().frames;
    queued.pop_front();
    if (!done.ok() || stopping_) {
      break;
    }
    if (!seeking_) {
      played_ += frames;
      taken_ = base::MonotonicClock::now();
      if (milliseconds(played_ - std::min(played_, shown_)) >= kReportEvery) {
        shown_ = played_;
        changed();
      }
    }
  }
  pumping_ = false;
}

void Player::changed() {
  ++generation_;
  auto waiting = std::move(waiting_);
  waiting_.clear();
  for (auto &context : waiting) {
    answer(context);
  }
}

void Player::answer(rpc::Preview::PlaybackContext &context) {
  auto results = context.results();
  results.setGeneration(generation_);
  results.setPosition(milliseconds(seeking_ ? *seeking_ : played_));
  results.setPlaying(playing_);
  results.setEnded(ended_);
  context.reply();
}

void Player::wait(rpc::Preview::PlaybackContext context, uint64_t since) {
  if (since != generation_) {
    answer(context);
    return;
  }
  waiting_.push_back(std::move(context));
}
} // namespace desktop::ui::files::previewer
