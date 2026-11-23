#include "reader.h"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iterator>
#include <sys/stat.h>
#include <unistd.h>

// What every container shares: where it is read from, and choosing the reader for what a file
// begins with. See library/media/README.md.
namespace desktop::media {
namespace {

class File : public Source {
public:
  File(int descriptor, uint64_t length) : descriptor_(descriptor), length_(length) {}
  ~File() override { ::close(descriptor_); }
  File(const File &) = delete;
  File &operator=(const File &) = delete;

  uint64_t length() const override { return length_; }

  bool read(uint64_t offset, void *into, size_t size) const override {
    if (offset > length_ || size > length_ - offset) {
      return false;
    }
    auto *bytes = static_cast<uint8_t *>(into);
    size_t done = 0;
    while (done < size) {
      auto got = ::pread(descriptor_, bytes + done, size - done, static_cast<off_t>(offset + done));
      if (got < 0 && errno == EINTR) {
        continue;
      }
      if (got <= 0) {
        return false;
      }
      done += static_cast<size_t>(got);
    }
    return true;
  }

private:
  int descriptor_;
  uint64_t length_;
};

class Memory : public Source {
public:
  explicit Memory(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
  uint64_t length() const override { return bytes_.size(); }
  bool read(uint64_t offset, void *into, size_t size) const override {
    if (offset > bytes_.size() || size > bytes_.size() - offset) {
      return false;
    }
    std::memcpy(into, bytes_.data() + offset, size);
    return true;
  }

private:
  std::vector<uint8_t> bytes_;
};

// Whether `head` holds `text`, which may hold zero bytes, at `offset`.
template <size_t N>
bool begins(std::span<const uint8_t> head, size_t offset, const char (&text)[N]) {
  constexpr size_t size = N - 1;
  return head.size() >= offset + size && std::memcmp(head.data() + offset, text, size) == 0;
}

// An MPEG transport stream's packets, 188 bytes each and each beginning 0x47, or a Blu-ray's,
// each after a four-byte time code: three in a row.
bool isTransportStream(std::span<const uint8_t> head) {
  for (size_t first : {0u, 4u}) {
    auto stride = first == 0 ? 188u : 192u;
    if (head.size() > first + 2 * stride && head[first] == 0x47 && head[first + stride] == 0x47 &&
        head[first + 2 * stride] == 0x47) {
      return true;
    }
  }
  return false;
}

// An Ogg stream any of whose first pages begins a Theora stream. Every stream's first page comes
// before any other page, so these are at the start.
bool isOggTheora(std::span<const uint8_t> head) {
  size_t at = 0;
  while (head.size() >= at + 27 && std::memcmp(head.data() + at, "OggS", 4) == 0) {
    // Only the pages that begin a stream.
    if (!(head[at + 5] & 0x02)) {
      break;
    }
    size_t segments = head[at + 26];
    if (head.size() < at + 27 + segments) {
      break;
    }
    size_t body = 0;
    for (size_t index = 0; index < segments; ++index) {
      body += head[at + 27 + index];
    }
    auto packet = at + 27 + segments;
    if (head.size() >= packet + 7 && std::memcmp(head.data() + packet, "\x80theora", 7) == 0) {
      return true;
    }
    at = packet + body;
  }
  return false;
}

// The bytes an AC-3 or E-AC-3 frame beginning at `frame` takes, or 0 for none.
size_t dolbyFrame(std::span<const uint8_t> head, size_t frame) {
  if (head.size() < frame + 6 || head[frame] != 0x0b || head[frame + 1] != 0x77) {
    return 0;
  }
  auto bsid = head[frame + 5] >> 3;
  if (bsid > 10 && bsid <= 16) {
    // E-AC-3 says its size in 16-bit words, less one.
    return ((static_cast<size_t>(head[frame + 2] & 0x07) << 8 | head[frame + 3]) + 1) * 2;
  }
  if (bsid > 10) {
    return 0;
  }
  // AC-3's follows from its rate and the code for its bit rate.
  constexpr uint32_t kRates[] = {48000, 44100, 32000};
  constexpr uint32_t kBitRates[] = {32,  40,  48,  56,  64,  80,  96,  112, 128, 160,
                                    192, 224, 256, 320, 384, 448, 512, 576, 640};
  auto rate = head[frame + 4] >> 6;
  auto code = head[frame + 4] & 0x3f;
  if (rate > 2 || code / 2 >= std::size(kBitRates)) {
    return 0;
  }
  size_t words = kBitRates[code / 2] * 96000 / kRates[rate];
  if (rate == 1) {
    words += code & 1;
  }
  return words * 2;
}

// AC-3 or E-AC-3 frames, two in a row, as a file of them alone holds them: the type of the first.
std::string_view dolbyType(std::span<const uint8_t> head) {
  auto size = dolbyFrame(head, 0);
  if (size == 0 || dolbyFrame(head, size) == 0) {
    return {};
  }
  return head[5] >> 3 > 10 ? "audio/eac3" : "audio/ac3";
}

// A DTS core frame, big-endian, followed by another where the head reaches.
bool isDts(std::span<const uint8_t> head) {
  auto synced = [&](size_t at) {
    return head.size() >= at + 8 && head[at] == 0x7f && head[at + 1] == 0xfe &&
           head[at + 2] == 0x80 && head[at + 3] == 0x01;
  };
  if (!synced(0)) {
    return false;
  }
  auto size = ((static_cast<size_t>(head[5] & 0x03) << 12) | (static_cast<size_t>(head[6]) << 4) |
               (head[7] >> 4)) +
              1;
  return size >= 96 && (head.size() < size + 8 || synced(size));
}
} // namespace

std::shared_ptr<Source> openFile(const char *path) {
  auto descriptor = ::open(path, O_RDONLY);
  if (descriptor < 0) {
    return nullptr;
  }
  struct stat information{};
  if (::fstat(descriptor, &information) != 0 || !S_ISREG(information.st_mode)) {
    ::close(descriptor);
    return nullptr;
  }
  return std::make_shared<File>(descriptor, static_cast<uint64_t>(information.st_size));
}

std::shared_ptr<Source> fromMemory(std::vector<uint8_t> bytes) {
  return std::make_shared<Memory>(std::move(bytes));
}

std::string_view identify(std::span<const uint8_t> head) {
  head = head.first(std::min(head.size(), kIdentifiedHead));
  if (isMp4(head)) {
    // QuickTime's own files name its brand, or begin with no file type box at all.
    auto quickTime = !begins(head, 4, "ftyp") || begins(head, 8, "qt  ");
    return quickTime ? "video/quicktime" : "video/mp4";
  }
  if (isMatroska(head)) {
    std::string_view start(reinterpret_cast<const char *>(head.data()),
                           std::min<size_t>(head.size(), 64));
    return start.find("webm") != std::string_view::npos ? "video/webm" : "video/x-matroska";
  }
  if (isAdts(head)) {
    return "audio/aac";
  }
  if (begins(head, 0, "RIFF") && begins(head, 8, "AVI ")) {
    return "video/x-msvideo";
  }
  if (begins(head, 0, "\x30\x26\xb2\x75\x8e\x66\xcf\x11\xa6\xd9\x00\xaa\x00\x62\xce\x6c")) {
    return "video/x-ms-asf";
  }
  if (begins(head, 0, "FLV\x01")) {
    return "video/x-flv";
  }
  if (isTransportStream(head)) {
    return "video/mp2t";
  }
  if (begins(head, 0, "\x00\x00\x01\xba") || begins(head, 0, "\x00\x00\x01\xb3")) {
    return "video/mpeg";
  }
  if (isOggTheora(head)) {
    return "video/ogg";
  }
  if (auto dolby = dolbyType(head); !dolby.empty()) {
    return dolby;
  }
  if (isDts(head)) {
    return "audio/vnd.dts";
  }
  if (begins(head, 0, "MAC ")) {
    return "audio/x-ape";
  }
  if (begins(head, 0, "wvpk")) {
    return "audio/x-wavpack";
  }
  if (begins(head, 0, "#!AMR\n") || begins(head, 0, "#!AMR-WB\n")) {
    return "audio/amr";
  }
  return {};
}

std::unique_ptr<Container> open(std::shared_ptr<Source> source) {
  if (!source) {
    return nullptr;
  }
  uint8_t head[16] = {};
  auto size = static_cast<size_t>(std::min<uint64_t>(source->length(), sizeof(head)));
  if (!source->read(0, head, size)) {
    return nullptr;
  }
  std::span<const uint8_t> start(head, size);
  if (isMp4(start)) {
    return openMp4(std::move(source));
  }
  if (isMatroska(start)) {
    return openMatroska(std::move(source));
  }
  if (isAdts(start)) {
    return openAdts(std::move(source));
  }
  return nullptr;
}
} // namespace desktop::media
