/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The terminal line discipline
 *   Desktop C++ Base Library
 **********************************************************/
#include "discipline.h"

#include <algorithm>
#include <utility>

namespace desktop::terminal {
namespace {

bool continuation(char byte) { return (static_cast<unsigned char>(byte) & 0xc0) == 0x80; }

// The length of the UTF-8 character the line ends with, so erasing removes a character rather than
// a byte of one.
uint32_t lastCharacter(const EditedLine &line) {
  uint32_t length = 0;
  while ((length < line.length) && (length < 4)) {
    ++length;
    if (!continuation(line.bytes[line.length - length])) {
      break;
    }
  }
  return length;
}

// What the line editor keeps as text: tab, and everything but the control characters.
bool text(char byte) {
  auto value = static_cast<unsigned char>(byte);
  return (byte == '\t') || ((value >= 0x20) && (value != 0x7f));
}

// The index after the escape sequence starting at `start`, or the end of `bytes` if it does not
// finish there: ESC [ with parameters and a final byte, ESC O and one byte, or ESC and one byte.
size_t pastEscape(std::string_view bytes, size_t start) {
  auto index = start + 1;
  if (index >= bytes.size()) {
    return index;
  }
  auto kind = bytes[index++];
  if (kind == 'O') {
    return std::min(index + 1, bytes.size());
  }
  if (kind != '[') {
    return index;
  }
  while (index < bytes.size()) {
    auto value = static_cast<unsigned char>(bytes[index++]);
    if ((value < 0x20) || (value > 0x3f)) {
      break;
    }
  }
  return index;
}
} // namespace

bool Discipline::insert(EditedLine &line, const InputQueue &queue, std::string_view bytes) {
  // Room for the newline that will end the line, both in the line and in the queue.
  auto room = queue.room();
  if (bytes.empty() || (line.length + bytes.size() >= kMaximumLine) ||
      (line.length + bytes.size() + 1 > room)) {
    return false;
  }
  std::copy(bytes.begin(), bytes.end(), line.bytes + line.length);
  line.length += static_cast<uint32_t>(bytes.size());
  return true;
}

bool Discipline::commit(EditedLine &line, InputQueue &queue, bool newline) {
  auto length = line.length + (newline ? 1u : 0u);
  if ((length > kMaximumLine) || (length > queue.room()) || !queue.canEndLine()) {
    return false;
  }
  queue.add(std::string_view(line.bytes, line.length));
  if (newline) {
    queue.add("\n");
  }
  (void)queue.endLine();
  line.length = 0;
  return true;
}

size_t Discipline::accept(const base::TerminalSettings &mode, EditedLine &line, InputQueue &queue,
                          std::string_view bytes, std::string &echo, uint32_t &signals) {
  auto signalling = [&mode](char byte) {
    return mode.signals && ((byte == kInterrupt) || (byte == kSuspend));
  };

  size_t index = 0;
  while (index < bytes.size()) {
    auto byte = bytes[index];

    // ISIG is only this: the event is the caller's to deliver.
    if (signalling(byte)) {
      queue.discard();
      line.length = 0;
      signals |= (byte == kInterrupt) ? kSignalInterrupt : kSignalStop;
      if (mode.echo) {
        echo += (byte == kInterrupt) ? "^C\n" : "^Z\n";
      }
      ++index;
      continue;
    }

    if (!mode.canonical) {
      // Everything up to the next signal character, or as much of it as fits.
      auto end = index;
      while ((end < bytes.size()) && !signalling(bytes[end])) {
        ++end;
      }
      auto taken = std::min(end - index, queue.room());
      if (!taken) {
        return index;
      }
      auto run = bytes.substr(index, taken);
      std::string translated;
      if (mode.translateReturn && (run.find('\r') != std::string_view::npos)) {
        translated = run;
        std::replace(translated.begin(), translated.end(), '\r', '\n');
        run = translated;
      }
      queue.add(run);
      if (mode.echo) {
        echo += run;
      }
      index += taken;
      if (index < end) {
        return index;
      }
      continue;
    }

    switch (byte) {
    case '\33':
      index = pastEscape(bytes, index);
      continue;
    case '\r':
    case '\n':
      if (commit(line, queue, true) && mode.echo) {
        echo += '\n';
      }
      ++index;
      continue;
    case kErase:
      if (line.length) {
        line.length -= lastCharacter(line);
        // Back, blank the cell, and back again: the screen's backspace moves without erasing, as a
        // line editor expects of a terminal.
        if (mode.echo) {
          echo += "\b \b";
        }
      }
      ++index;
      continue;
    case kKill:
      while (line.length) {
        line.length -= lastCharacter(line);
        if (mode.echo) {
          echo += "\b \b";
        }
      }
      ++index;
      continue;
    case kEndOfFile:
      // A boundary rather than a byte: a partial line becomes readable without a terminator, and
      // on an empty line exactly one read returns zero.
      (void)commit(line, queue, false);
      ++index;
      continue;
    default:
      break;
    }

    if (!text(byte)) {
      ++index;
      continue;
    }

    // A run of text, as much as fits without splitting a character; the rest is dropped, as a
    // terminal drops what is typed past its line.
    auto end = index;
    while ((end < bytes.size()) && text(bytes[end])) {
      ++end;
    }
    auto room = queue.room();
    size_t fits = 0;
    if ((line.length + 1 < kMaximumLine) && (line.length + 1 < room)) {
      fits =
          std::min<size_t>({end - index, kMaximumLine - 1 - line.length, room - 1 - line.length});
    }
    if (fits < end - index) {
      while (fits && continuation(bytes[index + fits])) {
        --fits;
      }
    }
    auto run = bytes.substr(index, fits);
    if (insert(line, queue, run) && mode.echo) {
      echo += run;
    }
    index = end;
  }
  return index;
}

void Discipline::change(const base::TerminalSettings &from, const base::TerminalSettings &to,
                        EditedLine &line, InputQueue &queue) {
  if (from.canonical == to.canonical) {
    return;
  }

  auto pending = queue.drain();
  if (from.canonical) {
    pending.append(line.bytes, line.length);
    line.length = 0;
    if (pending.size() > queue.room()) {
      pending.resize(queue.room());
    }
    queue.add(pending);
    return;
  }

  // Either ends a line: one typed in raw mode ends with the keyboard's carriage return.
  line.length = 0;
  for (auto byte : pending) {
    if ((byte == '\r') || (byte == '\n')) {
      if (!commit(line, queue, true)) {
        line.length = 0;
      }
    } else if (line.length + 1 < kMaximumLine) {
      line.bytes[line.length++] = byte;
    }
  }
}

std::string Discipline::processed(std::string_view output) {
  std::string bytes;
  bytes.reserve(output.size() + std::ranges::count(output, '\n'));
  for (auto byte : output) {
    if (byte == '\n') {
      bytes += '\r';
    }
    bytes += byte;
  }
  return bytes;
}

bool MemoryQueue::endLine() {
  if (!canEndLine()) {
    return false;
  }
  ends_.push_back(bytes_.size());
  return true;
}

void MemoryQueue::discard() {
  bytes_.clear();
  ends_.clear();
}

std::string MemoryQueue::drain() {
  ends_.clear();
  return std::exchange(bytes_, {});
}

std::string MemoryQueue::read(size_t count, bool canonical) {
  if (!count) {
    return {};
  }
  if (canonical && ends_.empty()) {
    return {};
  }

  auto limit = canonical ? ends_.front() : bytes_.size();
  auto moved = std::min(count, limit);
  auto data = bytes_.substr(0, moved);
  bytes_.erase(0, moved);

  // Line ends the read reached are consumed, an empty line's included.
  while (!ends_.empty() && (ends_.front() <= moved)) {
    ends_.pop_front();
    if (canonical) {
      break;
    }
  }
  for (auto &end : ends_) {
    end -= moved;
  }
  return data;
}
} // namespace desktop::terminal
