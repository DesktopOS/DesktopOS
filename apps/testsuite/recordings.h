#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Recordings and archives the suite's checks open, made here so that no encoder is needed on the
// build machine: WAV and AIFF as they are written, FLAC in uncompressed frames, MP3 as frames of
// silence, Ogg Vorbis and Ogg Opus through the system's encoders, and archives through libarchive's
// writers. See recordings.cpp.
namespace desktop::test_recordings {

// `frames` of a 440 Hz tone at `rate`, one channel.
std::vector<int16_t> tone(uint32_t rate, uint32_t frames);

// WAV with a chunk of a kind no reader knows and then a LIST INFO title, and AIFF, of `samples` at
// `rate`, one channel.
std::vector<uint8_t> wav(uint32_t rate, const std::vector<int16_t> &samples,
                         const std::string &title);
std::vector<uint8_t> aiff(uint32_t rate, const std::vector<int16_t> &samples);

// FLAC whose frames hold `samples` verbatim, with a Vorbis comment giving `title` and a front cover
// holding `picture`, an encoded image.
std::vector<uint8_t> flac(uint32_t rate, const std::vector<int16_t> &samples,
                          const std::string &title, const std::vector<uint8_t> &picture);

// MP3 of `frames` frames of silence at 44.1 kHz, 1152 samples each, after an ID3v2.3 tag giving
// `title` and a front cover holding `picture`.
std::vector<uint8_t> mp3(uint32_t frames, const std::string &title,
                         const std::vector<uint8_t> &picture);

// Ogg Vorbis and Ogg Opus of `samples`, one channel, at `rate` and at 48 kHz, with a TITLE comment.
std::vector<uint8_t> vorbis(uint32_t rate, const std::vector<int16_t> &samples,
                            const std::string &title);
std::vector<uint8_t> opus(const std::vector<int16_t> &samples, const std::string &title);

// An archive written by libarchive in `format` (ARCHIVE_FORMAT_*) with `filter` (ARCHIVE_FILTER_*)
// over it, holding a folder "docs" with "docs/readme.txt" of 11 bytes in it, and "notes.txt" of 5,
// both last modified at 1,700,000,000 seconds; or, given `files`, that many empty files instead.
std::vector<uint8_t> archive(int format, int filter, size_t files = 0);

// A Zip archive of `parts`, each a path and its contents, in that order.
std::vector<uint8_t> zip(const std::vector<std::pair<std::string, std::string>> &parts);
} // namespace desktop::test_recordings
