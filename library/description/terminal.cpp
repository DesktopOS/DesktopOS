/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Commands' output as descriptions
 *   Desktop Description Library
 **********************************************************/
#include <algorithm>
#include <base/pseudoterminal.h>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <description/description.h>
#include <description/terminal.h>
#include <description/wire.h>
#include <exception>
#include <unistd.h>

namespace desktop::description {
namespace {

constexpr std::string_view kMore = "more";
constexpr std::string_view kLast = "last";
constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string encoded(std::string_view bytes) {
  std::string text;
  text.reserve((bytes.size() + 2) / 3 * 4);
  for (size_t at = 0; at < bytes.size(); at += 3) {
    uint32_t group = 0;
    for (size_t index = 0; index < 3; ++index) {
      group = group << 8 |
              (at + index < bytes.size() ? static_cast<unsigned char>(bytes[at + index]) : 0u);
    }
    auto given = std::min<size_t>(3, bytes.size() - at);
    for (size_t index = 0; index < 4; ++index) {
      text.push_back(index <= given ? kAlphabet[(group >> (18 - 6 * index)) & 0x3f] : '=');
    }
  }
  return text;
}

// Adds what base64 stands for to `into`. False for anything else.
bool decode(std::string_view text, std::string &into) {
  uint32_t group = 0;
  unsigned held = 0;
  while (text.ends_with('=')) {
    text.remove_suffix(1);
  }
  for (auto character : text) {
    uint32_t value;
    if (character >= 'A' && character <= 'Z') {
      value = static_cast<uint32_t>(character - 'A');
    } else if (character >= 'a' && character <= 'z') {
      value = static_cast<uint32_t>(character - 'a') + 26;
    } else if (character >= '0' && character <= '9') {
      value = static_cast<uint32_t>(character - '0') + 52;
    } else if (character == '+') {
      value = 62;
    } else if (character == '/') {
      value = 63;
    } else {
      return false;
    }
    group = group << 6 | value;
    held += 6;
    if (held >= 8) {
      held -= 8;
      into.push_back(static_cast<char>(group >> held & 0xff));
    }
  }
  return true;
}

// The directory this process is in, by way of HOME where it is inside it: a shell calls the home
// folder that, and a process is told where it is with links resolved. Empty if it has no name.
std::string workingDirectory() {
  char resolved[PATH_MAX], home[PATH_MAX];
  if (!::getcwd(resolved, sizeof resolved)) {
    return {};
  }
  std::string_view here = resolved;
  if (const auto *named = std::getenv("HOME"); named && ::realpath(named, home)) {
    auto length = std::strlen(home);
    if (here.starts_with(home) && (here.size() == length || here[length] == '/')) {
      return named + std::string(here.substr(length));
    }
  }
  return resolved;
}

bool writable(const Table &table) {
  return table.columns.size() <= kMaximumOutputColumns && table.rows.size() <= kMaximumOutputRows &&
         table.commands.size() <= kMaximumOutputCommands && sound(table);
}

std::optional<Output> readOutput(const std::string &bytes) {
  if (bytes.empty() || bytes.size() % sizeof(capnp::word)) {
    return std::nullopt;
  }
  std::vector<capnp::word> words(bytes.size() / sizeof(capnp::word));
  std::memcpy(words.data(), bytes.data(), bytes.size());
  try {
    // Reading looks at each word at most twice, so one whose pointers lead to the same words again
    // and again cannot come to more than was sent.
    capnp::ReaderOptions limits;
    limits.traversalLimitInWords = 2 * words.size() + 64;
    capnp::FlatArrayMessageReader message(kj::arrayPtr(words.data(), words.size()), limits);
    auto from = message.getRoot<::Description::Output>();
    Output output;
    read(from.getTable(), output.table);
    output.text = std::string(from.getText().cStr(), from.getText().size());
    output.directory = std::string(from.getDirectory().cStr(), from.getDirectory().size());
    if (!writable(output.table)) {
      return std::nullopt;
    }
    return output;
  } catch (const kj::Exception &) {
    return std::nullopt;
  }
}

} // namespace

bool draws(int descriptor) { return base::terminalDescribes(descriptor); }

std::vector<std::string> piecesOf(const Output &output, uint64_t writer) {
  if (!writable(output.table)) {
    return {};
  }
  capnp::MallocMessageBuilder message;
  auto into = message.initRoot<::Description::Output>();
  write(output.table, into.initTable());
  into.setText(output.text);
  into.setDirectory(output.directory);
  auto words = capnp::messageToFlatArray(message);
  auto bytes = words.asBytes();
  if (bytes.size() > kMaximumOutputBytes) {
    return {};
  }
  std::string_view left(reinterpret_cast<const char *>(bytes.begin()), bytes.size());
  auto name = std::to_string(writer);
  // Whole groups of three bytes, so that only the last piece is padded.
  auto overhead = 2 + kPiece.size() + name.size() + 1 + kMore.size() + 1 + 2;
  auto each = (kMaximumPiece - overhead) / 4 * 3;
  std::vector<std::string> pieces;
  while (!left.empty()) {
    auto taken = left.substr(0, each);
    left.remove_prefix(taken.size());
    std::string piece = "\33_";
    piece += kPiece;
    piece += name;
    piece += ";";
    piece += left.empty() ? kLast : kMore;
    piece += ";";
    piece += encoded(taken);
    piece += "\33\\";
    pieces.push_back(std::move(piece));
  }
  return pieces;
}

bool describe(int descriptor, Output output) {
  if (!draws(descriptor)) {
    return false;
  }
  if (output.directory.empty()) {
    output.directory = workingDirectory();
  }
  auto pieces = piecesOf(output, static_cast<uint64_t>(::getpid()));
  for (const auto &piece : pieces) {
    // Each in one write, which another program's cannot come in the middle of.
    std::string_view left = piece;
    while (!left.empty()) {
      auto written = ::write(descriptor, left.data(), left.size());
      if (written < 0 && errno == EINTR) {
        continue;
      }
      // The terminal has gone, and the text would not reach it either.
      if (written <= 0) {
        return true;
      }
      left.remove_prefix(static_cast<size_t>(written));
    }
  }
  return !pieces.empty();
}

std::optional<Output> OutputReader::take(std::string_view piece) {
  auto name = piece.substr(0, piece.find(';'));
  piece.remove_prefix(std::min(piece.size(), name.size() + 1));
  auto kind = piece.substr(0, piece.find(';'));
  piece.remove_prefix(std::min(piece.size(), kind.size() + 1));
  if (name.empty() || (kind != kMore && kind != kLast)) {
    return std::nullopt;
  }
  auto found = std::ranges::find(writers_, name, &std::pair<std::string, std::string>::first);
  std::pair<std::string, std::string> writer(name, "");
  if (found != writers_.end()) {
    writer = std::move(*found);
    writers_.erase(found);
  }
  if (!decode(piece, writer.second) || writer.second.size() > kMaximumOutputBytes) {
    return std::nullopt;
  }
  if (kind == kLast) {
    return readOutput(writer.second);
  }
  writers_.push_back(std::move(writer));
  if (writers_.size() > kMaximumWriters) {
    writers_.erase(writers_.begin());
  }
  return std::nullopt;
}
} // namespace desktop::description
