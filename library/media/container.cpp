#include "reader.h"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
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
} // namespace

const char *nameOf(Codec codec) {
  switch (codec) {
  case Codec::kH264:
    return "H.264";
  case Codec::kHevc:
    return "HEVC";
  case Codec::kVp8:
    return "VP8";
  case Codec::kVp9:
    return "VP9";
  case Codec::kAv1:
    return "AV1";
  case Codec::kAac:
    return "AAC";
  case Codec::kOpus:
    return "Opus";
  case Codec::kVorbis:
    return "Vorbis";
  case Codec::kMp3:
    return "MP3";
  case Codec::kFlac:
    return "FLAC";
  case Codec::kUnknown:
    break;
  }
  return "";
}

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

bool recognized(std::span<const uint8_t> head) {
  return isMp4(head) || isMatroska(head) || isAdts(head);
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
