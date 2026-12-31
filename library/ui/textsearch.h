#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem/name.h>
#include <string>
#include <string_view>
#include <vector>

// Finding text in a file's bytes, ignoring case as names do. Nothing is parsed: bytes are compared
// as they come, so a file can hold anything. See library/ui/files.md#searching.
namespace desktop::ui::files {

class TextSearch {
public:
  // How much is read at a time.
  static constexpr size_t kPiece = 256 * 1024;

  explicit TextSearch(std::string_view sought) : sought_(sought) {
    if (sought_.empty()) {
      return;
    }
    size_t at = 0;
    auto first = filesystem::nextFolded(sought_, at);
    for (unsigned byte = 0; byte < 256; ++byte) {
      // A character of several bytes can compare as one of a single byte does, as the Kelvin sign
      // does as k, so each byte that begins one may begin a match.
      begins_[byte] = byte < 0x80 ? text::fold(byte) == first
                                  : byte >= 0xc0 || byte == static_cast<uint8_t>(sought_.front());
    }
  }

  // Whether the text is in a file, which `read` gives in order, a call at a time: it puts at most
  // `count` bytes at `into` and returns how many, or none at the end or to stop. A file with a zero
  // byte in the first piece is not text, and holds nothing.
  template <typename Read> bool in(Read read) {
    // What may begin a match that the next piece ends is kept from one to the next: no more bytes
    // than characters are sought, of at most four each.
    const size_t kept = 4 * sought_.size();
    buffer_.resize(kPiece + kept);
    size_t held = 0;
    for (bool first = true; !sought_.empty(); first = false) {
      auto count = read(buffer_.data() + held, kPiece);
      if (count <= 0) {
        return false;
      }
      std::string_view bytes(buffer_.data(), held + static_cast<size_t>(count));
      if (first && bytes.contains('\0')) {
        return false;
      }
      if (holds(bytes)) {
        return true;
      }
      held = bytes.size() < kept ? bytes.size() : kept;
      std::char_traits<char>::move(buffer_.data(), bytes.data() + bytes.size() - held, held);
    }
    return false;
  }

private:
  bool holds(std::string_view bytes) const {
    for (size_t at = 0; at < bytes.size(); ++at) {
      if (begins_[static_cast<uint8_t>(bytes[at])] &&
          filesystem::nameBegins(bytes.substr(at), sought_)) {
        return true;
      }
    }
    return false;
  }

  std::string sought_;
  bool begins_[256] = {}; // the bytes a match can begin with
  std::vector<char> buffer_;
};
} // namespace desktop::ui::files
