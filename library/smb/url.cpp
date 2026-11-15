/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   smb:// URLs
 *   Desktop SMB Client
 **********************************************************/
#include <smb/url.h>

namespace desktop::smb {
namespace {

bool unescape(std::string_view text, std::string &into) {
  into.clear();
  for (size_t at = 0; at < text.size(); ++at) {
    if (text[at] != '%') {
      into.push_back(text[at]);
      continue;
    }
    if (at + 2 >= text.size()) {
      return false;
    }
    auto digit = [](char character) -> int {
      if ((character >= '0') && (character <= '9')) {
        return character - '0';
      }
      if ((character >= 'a') && (character <= 'f')) {
        return character - 'a' + 10;
      }
      if ((character >= 'A') && (character <= 'F')) {
        return character - 'A' + 10;
      }
      return -1;
    };
    auto high = digit(text[at + 1]);
    auto low = digit(text[at + 2]);
    if ((high < 0) || (low < 0)) {
      return false;
    }
    into.push_back(static_cast<char>((high << 4) | low));
    at += 2;
  }
  return true;
}
} // namespace

std::string Location::loginHost() const {
  auto named = (host.find(':') != std::string::npos) ? "[" + host + "]" : host;
  return (port == kDefaultPort) ? named : named + ":" + std::to_string(port);
}

std::string Location::loginUser() const { return domain.empty() ? user : domain + "\\" + user; }

std::string Location::url() const {
  // Escapes a byte that would end the part it is in, or that a URL may not hold.
  auto escaped = [](std::string_view text, std::string_view ending) {
    static constexpr char kDigits[] = "0123456789ABCDEF";
    std::string out;
    for (auto character : text) {
      auto byte = static_cast<unsigned char>(character);
      if ((byte <= ' ') || (byte >= 0x7f) || (character == '%') || (character == '?') ||
          (character == '#') || (ending.find(character) != std::string_view::npos)) {
        out += '%';
        out += kDigits[byte >> 4];
        out += kDigits[byte & 15];
      } else {
        out += character;
      }
    }
    return out;
  };
  std::string out = "smb://";
  if (!user.empty()) {
    if (!domain.empty()) {
      out += escaped(domain, ";@/:\\") + ";";
    }
    out += escaped(user, ";@/:\\") + "@";
  }
  out += loginHost();
  if (!share.empty()) {
    out += "/" + escaped(share, "/");
    if (!path.empty()) {
      out += "/" + escaped(path, "");
    }
  }
  return out;
}

bool parse(std::string_view url, Location &into) {
  constexpr std::string_view kScheme = "smb://";
  if ((url.size() < kScheme.size()) || (url.substr(0, kScheme.size()) != kScheme)) {
    return false;
  }
  into = Location();
  auto rest = url.substr(kScheme.size());
  auto slash = rest.find('/');
  auto authority = rest.substr(0, slash);
  auto path = (slash == std::string_view::npos) ? std::string_view() : rest.substr(slash + 1);

  auto at = authority.rfind('@');
  if (at != std::string_view::npos) {
    auto identity = authority.substr(0, at);
    authority = authority.substr(at + 1);
    auto separator = identity.find(';');
    if (separator != std::string_view::npos) {
      if (!unescape(identity.substr(0, separator), into.domain)) {
        return false;
      }
      identity = identity.substr(separator + 1);
    }
    // A password in the URL is never used: the key agent keeps it.
    auto colon = identity.find(':');
    if (!unescape(identity.substr(0, colon), into.user) || into.user.empty()) {
      return false;
    }
    auto backslash = into.user.find('\\');
    if (into.domain.empty() && (backslash != std::string::npos)) {
      into.domain = into.user.substr(0, backslash);
      into.user.erase(0, backslash + 1);
    }
  }

  std::string_view port;
  if (!authority.empty() && (authority.front() == '[')) {
    auto close = authority.find(']');
    if (close == std::string_view::npos) {
      return false;
    }
    into.host = authority.substr(1, close - 1);
    auto after = authority.substr(close + 1);
    if (!after.empty()) {
      if (after.front() != ':') {
        return false;
      }
      port = after.substr(1);
    }
  } else {
    auto colon = authority.find(':');
    into.host = authority.substr(0, colon);
    if (colon != std::string_view::npos) {
      port = authority.substr(colon + 1);
    }
  }
  if (into.host.empty()) {
    return false;
  }
  if (!port.empty()) {
    unsigned value = 0;
    for (auto character : port) {
      if ((character < '0') || (character > '9') || (value > 6553)) {
        return false;
      }
      value = value * 10 + static_cast<unsigned>(character - '0');
    }
    if (!value || (value > 65535)) {
      return false;
    }
    into.port = static_cast<uint16_t>(value);
  }

  auto shareEnd = path.find('/');
  if (!unescape(path.substr(0, shareEnd), into.share)) {
    return false;
  }
  if (shareEnd != std::string_view::npos) {
    std::string within;
    if (!unescape(path.substr(shareEnd + 1), within)) {
      return false;
    }
    // Repeated, leading and trailing slashes name nothing.
    for (size_t start = 0; start <= within.size();) {
      auto end = within.find('/', start);
      if (end == std::string::npos) {
        end = within.size();
      }
      if (end > start) {
        if (!into.path.empty()) {
          into.path.push_back('/');
        }
        into.path.append(within, start, end - start);
      }
      start = end + 1;
    }
  }
  return true;
}
} // namespace desktop::smb
