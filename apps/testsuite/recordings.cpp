/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include "recordings.h"

#include <archive.h>
#include <archive_entry.h>
#include <cmath>
#include <cstring>
#include <ogg/ogg.h>
#include <opus.h>
#include <vorbis/codec.h>
#include <vorbis/vorbisenc.h>

namespace desktop::test_recordings {
namespace {

void putLittle(std::vector<uint8_t> &out, uint64_t value, int bytes) {
  for (int at = 0; at < bytes; ++at) {
    out.push_back(static_cast<uint8_t>(value >> (8 * at)));
  }
}

void putBig(std::vector<uint8_t> &out, uint64_t value, int bytes) {
  for (int at = bytes - 1; at >= 0; --at) {
    out.push_back(static_cast<uint8_t>(value >> (8 * at)));
  }
}

void putText(std::vector<uint8_t> &out, const std::string &text) {
  out.insert(out.end(), text.begin(), text.end());
}

// The pages an Ogg stream has made so far, appended to `out`; every page with `flush`.
void drain(ogg_stream_state &stream, std::vector<uint8_t> &out, bool flush) {
  ogg_page page;
  while (flush ? ogg_stream_flush(&stream, &page) : ogg_stream_pageout(&stream, &page)) {
    out.insert(out.end(), page.header, page.header + page.header_len);
    out.insert(out.end(), page.body, page.body + page.body_len);
  }
}
} // namespace

std::vector<int16_t> tone(uint32_t rate, uint32_t frames) {
  std::vector<int16_t> samples(frames);
  for (uint32_t at = 0; at < frames; ++at) {
    samples[at] = static_cast<int16_t>(8000 * std::sin(2 * M_PI * 440 * at / rate));
  }
  return samples;
}

std::vector<uint8_t> wav(uint32_t rate, const std::vector<int16_t> &samples,
                         const std::string &title) {
  // A LIST INFO chunk holding INAM, the title, NUL-ended and padded to an even length.
  std::vector<uint8_t> info;
  putText(info, "INFO");
  putText(info, "INAM");
  auto named = title.size() + 1;
  putLittle(info, named, 4);
  putText(info, title);
  info.push_back(0);
  if (named % 2) {
    info.push_back(0);
  }
  // A chunk no reader knows, which dr_wav keeps as metadata of its own kind ahead of the title.
  const std::string unknown = "Something else";
  std::vector<uint8_t> out;
  putText(out, "RIFF");
  putLittle(out, 4 + 24 + 8 + unknown.size() + 8 + info.size() + 8 + samples.size() * 2, 4);
  putText(out, "WAVEfmt ");
  putLittle(out, 16, 4);
  putLittle(out, 1, 2);
  putLittle(out, 1, 2);
  putLittle(out, rate, 4);
  putLittle(out, rate * 2, 4);
  putLittle(out, 2, 2);
  putLittle(out, 16, 2);
  putText(out, "xtra");
  putLittle(out, unknown.size(), 4);
  putText(out, unknown);
  putText(out, "LIST");
  putLittle(out, info.size(), 4);
  out.insert(out.end(), info.begin(), info.end());
  putText(out, "data");
  putLittle(out, samples.size() * 2, 4);
  for (auto sample : samples) {
    putLittle(out, static_cast<uint16_t>(sample), 2);
  }
  return out;
}

std::vector<uint8_t> aiff(uint32_t rate, const std::vector<int16_t> &samples) {
  std::vector<uint8_t> out;
  putText(out, "FORM");
  putBig(out, 4 + 26 + 16 + samples.size() * 2, 4);
  putText(out, "AIFFCOMM");
  putBig(out, 18, 4);
  putBig(out, 1, 2);
  putBig(out, samples.size(), 4);
  putBig(out, 16, 2);
  // The rate as an 80-bit extended float: a biased exponent and a mantissa with its leading one.
  int exponent = 0;
  while ((uint64_t(1) << (exponent + 1)) <= rate) {
    ++exponent;
  }
  putBig(out, 16383 + exponent, 2);
  putBig(out, uint64_t(rate) << (63 - exponent), 8);
  putText(out, "SSND");
  putBig(out, 8 + samples.size() * 2, 4);
  putBig(out, 0, 4);
  putBig(out, 0, 4);
  for (auto sample : samples) {
    putBig(out, static_cast<uint16_t>(sample), 2);
  }
  return out;
}

std::vector<uint8_t> flac(uint32_t rate, const std::vector<int16_t> &samples,
                          const std::string &title, const std::vector<uint8_t> &picture) {
  constexpr uint32_t kBlock = 1152;
  std::vector<uint8_t> out;
  putText(out, "fLaC");
  // STREAMINFO: block sizes, frame sizes unknown, rate, one channel of 16 bits, the sample count
  // and no MD5.
  out.push_back(0);
  putBig(out, 34, 3);
  putBig(out, kBlock, 2);
  putBig(out, kBlock, 2);
  putBig(out, 0, 3);
  putBig(out, 0, 3);
  putBig(out, (uint64_t(rate) << 44) | (uint64_t(0) << 41) | (uint64_t(15) << 36) | samples.size(),
         8);
  out.insert(out.end(), 16, 0);
  // VORBIS_COMMENT, little-endian as Vorbis writes it.
  std::vector<uint8_t> comment;
  putLittle(comment, 4, 4);
  putText(comment, "test");
  putLittle(comment, 1, 4);
  putLittle(comment, 6 + title.size(), 4);
  putText(comment, "TITLE=" + title);
  out.push_back(4);
  putBig(out, comment.size(), 3);
  out.insert(out.end(), comment.begin(), comment.end());
  // PICTURE, the last metadata block: a front cover.
  std::vector<uint8_t> block;
  putBig(block, 3, 4);
  putBig(block, 9, 4);
  putText(block, "image/png");
  putBig(block, 0, 4);
  // Its width, height, depth and colors, unknown.
  block.insert(block.end(), 16, 0);
  putBig(block, picture.size(), 4);
  block.insert(block.end(), picture.begin(), picture.end());
  out.push_back(0x80 | 6);
  putBig(out, block.size(), 3);
  out.insert(out.end(), block.begin(), block.end());

  auto crc8 = [](const uint8_t *bytes, size_t size) {
    uint8_t crc = 0;
    for (size_t at = 0; at < size; ++at) {
      crc ^= bytes[at];
      for (int bit = 0; bit < 8; ++bit) {
        crc = static_cast<uint8_t>(crc & 0x80 ? (crc << 1) ^ 0x07 : crc << 1);
      }
    }
    return crc;
  };
  auto crc16 = [](const uint8_t *bytes, size_t size) {
    uint16_t crc = 0;
    for (size_t at = 0; at < size; ++at) {
      crc ^= static_cast<uint16_t>(bytes[at] << 8);
      for (int bit = 0; bit < 8; ++bit) {
        crc = static_cast<uint16_t>(crc & 0x8000 ? (crc << 1) ^ 0x8005 : crc << 1);
      }
    }
    return crc;
  };
  for (size_t start = 0, number = 0; start < samples.size(); start += kBlock, ++number) {
    auto count = std::min<size_t>(kBlock, samples.size() - start);
    std::vector<uint8_t> frame = {0xff, 0xf8,
                                  // The block size in 16 bits after the number; the rate from
                                  // STREAMINFO.
                                  0x70,
                                  // One channel, 16 bits.
                                  0x08,
                                  // The frame number, under 128 so one byte of its UTF-8-like code.
                                  static_cast<uint8_t>(number)};
    putBig(frame, count - 1, 2);
    frame.push_back(crc8(frame.data(), frame.size()));
    // A verbatim subframe with no wasted bits.
    frame.push_back(0x02);
    for (size_t at = 0; at < count; ++at) {
      putBig(frame, static_cast<uint16_t>(samples[start + at]), 2);
    }
    putBig(frame, crc16(frame.data(), frame.size()), 2);
    out.insert(out.end(), frame.begin(), frame.end());
  }
  return out;
}

std::vector<uint8_t> mp3(uint32_t frames, const std::string &title,
                         const std::vector<uint8_t> &picture) {
  std::vector<uint8_t> tag;
  auto frameOf = [&tag](const char *id, const std::vector<uint8_t> &body) {
    putText(tag, id);
    putBig(tag, body.size(), 4);
    putBig(tag, 0, 2);
    tag.insert(tag.end(), body.begin(), body.end());
  };
  std::vector<uint8_t> name = {0};
  putText(name, title);
  frameOf("TIT2", name);
  std::vector<uint8_t> cover = {0};
  putText(cover, "image/png");
  cover.push_back(0);
  cover.push_back(3);
  cover.push_back(0);
  cover.insert(cover.end(), picture.begin(), picture.end());
  frameOf("APIC", cover);
  std::vector<uint8_t> out = {'I', 'D', '3', 3, 0, 0};
  auto size = tag.size();
  for (int shift : {21, 14, 7, 0}) {
    out.push_back(static_cast<uint8_t>((size >> shift) & 0x7f));
  }
  out.insert(out.end(), tag.begin(), tag.end());
  // MPEG-1 Layer III at 128 kbit/s and 44.1 kHz, mono, without CRC or padding: 417 bytes, the
  // side information and main data all zeros, which decodes to silence.
  for (uint32_t frame = 0; frame < frames; ++frame) {
    out.insert(out.end(), {0xff, 0xfb, 0x90, 0xc0});
    out.insert(out.end(), 417 - 4, 0);
  }
  return out;
}

std::vector<uint8_t> vorbis(uint32_t rate, const std::vector<int16_t> &samples,
                            const std::string &title) {
  std::vector<uint8_t> out;
  vorbis_info info;
  vorbis_info_init(&info);
  if (vorbis_encode_init_vbr(&info, 1, static_cast<long>(rate), 0.4f) != 0) {
    vorbis_info_clear(&info);
    return out;
  }
  vorbis_comment comment;
  vorbis_comment_init(&comment);
  vorbis_comment_add_tag(&comment, "TITLE", title.c_str());
  vorbis_dsp_state dsp;
  vorbis_block block;
  vorbis_analysis_init(&dsp, &info);
  vorbis_block_init(&dsp, &block);
  ogg_stream_state stream;
  ogg_stream_init(&stream, 1);
  ogg_packet header, commentHeader, codebooks;
  vorbis_analysis_headerout(&dsp, &comment, &header, &commentHeader, &codebooks);
  ogg_stream_packetin(&stream, &header);
  ogg_stream_packetin(&stream, &commentHeader);
  ogg_stream_packetin(&stream, &codebooks);
  drain(stream, out, true);
  auto encode = [&] {
    while (vorbis_analysis_blockout(&dsp, &block) == 1) {
      vorbis_analysis(&block, nullptr);
      vorbis_bitrate_addblock(&block);
      ogg_packet packet;
      while (vorbis_bitrate_flushpacket(&dsp, &packet)) {
        ogg_stream_packetin(&stream, &packet);
        drain(stream, out, false);
      }
    }
  };
  for (size_t start = 0; start < samples.size(); start += 1024) {
    auto count = std::min<size_t>(1024, samples.size() - start);
    auto **buffer = vorbis_analysis_buffer(&dsp, static_cast<int>(count));
    for (size_t at = 0; at < count; ++at) {
      buffer[0][at] = samples[start + at] / 32768.0f;
    }
    vorbis_analysis_wrote(&dsp, static_cast<int>(count));
    encode();
  }
  vorbis_analysis_wrote(&dsp, 0);
  encode();
  drain(stream, out, true);
  ogg_stream_clear(&stream);
  vorbis_block_clear(&block);
  vorbis_dsp_clear(&dsp);
  vorbis_comment_clear(&comment);
  vorbis_info_clear(&info);
  return out;
}

std::vector<uint8_t> opus(const std::vector<int16_t> &samples, const std::string &title) {
  std::vector<uint8_t> out;
  int error = 0;
  auto *encoder = opus_encoder_create(48000, 1, OPUS_APPLICATION_AUDIO, &error);
  if (!encoder) {
    return out;
  }
  opus_int32 preskip = 0;
  opus_encoder_ctl(encoder, OPUS_GET_LOOKAHEAD(&preskip));
  ogg_stream_state stream;
  ogg_stream_init(&stream, 1);
  std::vector<uint8_t> head;
  putText(head, "OpusHead");
  head.push_back(1);
  head.push_back(1);
  putLittle(head, static_cast<uint32_t>(preskip), 2);
  putLittle(head, 48000, 4);
  putLittle(head, 0, 2);
  head.push_back(0);
  std::vector<uint8_t> tags;
  putText(tags, "OpusTags");
  putLittle(tags, 4, 4);
  putText(tags, "test");
  putLittle(tags, 1, 4);
  putLittle(tags, 6 + title.size(), 4);
  putText(tags, "TITLE=" + title);
  int64_t number = 0;
  auto add = [&](std::vector<uint8_t> &bytes, int64_t granule, bool first, bool last) {
    ogg_packet packet{};
    packet.packet = bytes.data();
    packet.bytes = static_cast<long>(bytes.size());
    packet.b_o_s = first;
    packet.e_o_s = last;
    packet.granulepos = granule;
    packet.packetno = number++;
    ogg_stream_packetin(&stream, &packet);
  };
  add(head, 0, true, false);
  drain(stream, out, true);
  add(tags, 0, false, false);
  drain(stream, out, true);
  // 20 ms frames, the last padded with silence; the granule counts what the decoder gives, the
  // pre-skip included, and the last page's says where the samples end.
  constexpr size_t kFrame = 960;
  for (size_t start = 0; start < samples.size(); start += kFrame) {
    std::vector<int16_t> frame(kFrame, 0);
    std::copy(samples.begin() + static_cast<ptrdiff_t>(start),
              samples.begin() + static_cast<ptrdiff_t>(std::min(samples.size(), start + kFrame)),
              frame.begin());
    std::vector<uint8_t> packet(1500);
    auto bytes = opus_encode(encoder, frame.data(), static_cast<int>(kFrame), packet.data(),
                             static_cast<opus_int32>(packet.size()));
    if (bytes < 0) {
      break;
    }
    packet.resize(static_cast<size_t>(bytes));
    auto last = start + kFrame >= samples.size();
    auto granule = preskip + static_cast<int64_t>(last ? samples.size() : start + kFrame);
    add(packet, granule, false, last);
    drain(stream, out, last);
  }
  ogg_stream_clear(&stream);
  opus_encoder_destroy(encoder);
  return out;
}
std::vector<uint8_t> archive(int format, int filter, size_t files) {
  std::vector<uint8_t> out(4u << 20);
  size_t used = 0;
  auto *writer = archive_write_new();
  archive_write_set_format(writer, format);
  if (filter != ARCHIVE_FILTER_NONE) {
    archive_write_add_filter(writer, filter);
  }
  if (archive_write_open_memory(writer, out.data(), out.size(), &used) != ARCHIVE_OK) {
    archive_write_free(writer);
    return {};
  }
  auto add = [writer](const char *path, bool folder, std::string_view contents) {
    auto *entry = archive_entry_new();
    archive_entry_set_pathname(entry, path);
    archive_entry_set_filetype(entry, folder ? AE_IFDIR : AE_IFREG);
    archive_entry_set_perm(entry, folder ? 0755 : 0644);
    archive_entry_set_size(entry, static_cast<la_int64_t>(contents.size()));
    archive_entry_set_mtime(entry, 1700000000, 0);
    archive_write_header(writer, entry);
    if (!contents.empty()) {
      archive_write_data(writer, contents.data(), contents.size());
    }
    archive_entry_free(entry);
  };
  if (files) {
    for (size_t index = 0; index < files; ++index) {
      add(("file" + std::to_string(index)).c_str(), false, {});
    }
  } else {
    add("docs/", true, {});
    add("docs/readme.txt", false, "Read me, ok");
    add("notes.txt", false, "Notes");
  }
  auto closed = archive_write_close(writer) == ARCHIVE_OK;
  archive_write_free(writer);
  if (!closed) {
    return {};
  }
  out.resize(used);
  return out;
}
std::vector<uint8_t> zip(const std::vector<std::pair<std::string, std::string>> &parts) {
  std::vector<uint8_t> out(4u << 20);
  size_t used = 0;
  auto *writer = archive_write_new();
  archive_write_set_format_zip(writer);
  if (archive_write_open_memory(writer, out.data(), out.size(), &used) != ARCHIVE_OK) {
    archive_write_free(writer);
    return {};
  }
  for (const auto &[path, contents] : parts) {
    auto *entry = archive_entry_new();
    archive_entry_set_pathname(entry, path.c_str());
    archive_entry_set_filetype(entry, AE_IFREG);
    archive_entry_set_perm(entry, 0644);
    archive_entry_set_size(entry, static_cast<la_int64_t>(contents.size()));
    archive_write_header(writer, entry);
    archive_write_data(writer, contents.data(), contents.size());
    archive_entry_free(entry);
  }
  auto closed = archive_write_close(writer) == ARCHIVE_OK;
  archive_write_free(writer);
  if (!closed) {
    return {};
  }
  out.resize(used);
  return out;
}
} // namespace desktop::test_recordings
