/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the key agent keeps
 *   Desktop Key Agent
 **********************************************************/
#include "store.h"

#include <algorithm>
#include <filesystem/name.h>
#include <utility>

namespace desktop::keys {
namespace {

constexpr size_t kLongestName = 64;

std::string hex(const std::vector<uint8_t> &bytes) {
  constexpr const char *kDigits = "0123456789abcdef";
  std::string text;
  for (auto byte : bytes) {
    text += kDigits[byte >> 4];
    text += kDigits[byte & 15];
  }
  return text;
}

bool fromHex(std::string_view text, std::vector<uint8_t> &bytes) {
  bytes.clear();
  if (text.size() % 2) {
    return false;
  }
  auto digit = [](char character) {
    return ((character >= '0') && (character <= '9'))   ? character - '0'
           : ((character >= 'a') && (character <= 'f')) ? character - 'a' + 10
           : ((character >= 'A') && (character <= 'F')) ? character - 'A' + 10
                                                        : -1;
  };
  for (size_t at = 0; at < text.size(); at += 2) {
    auto high = digit(text[at]), low = digit(text[at + 1]);
    if ((high < 0) || (low < 0)) {
      return false;
    }
    bytes.push_back(static_cast<uint8_t>((high << 4) | low));
  }
  return true;
}

bool nameCharacter(char character) {
  return ((character >= 'a') && (character <= 'z')) || ((character >= 'A') && (character <= 'Z')) ||
         ((character >= '0') && (character <= '9')) || (character == '.') || (character == '_') ||
         (character == '-') || (character == '+') || (character == '@');
}

bool taken(const std::vector<std::string> &names, std::string_view name) {
  return std::ranges::any_of(
      names, [&](const std::string &held) { return filesystem::sameName(held, name); });
}
} // namespace

bool KeptPassword::same(const KeptPassword &other) const {
  return filesystem::sameName(protocol, other.protocol) && filesystem::sameName(host, other.host) &&
         (path == other.path) && (username == other.username);
}

std::string_view hostName(std::string_view host) {
  // An IPv6 literal is bracketed, so its colons are not a port's.
  auto colon = host.rfind(':');
  auto bracket = host.rfind(']');
  if ((colon == std::string_view::npos) ||
      ((bracket != std::string_view::npos) && (bracket > colon))) {
    return host;
  }
  return host.substr(0, colon);
}

bool checkLogin(const KeptPassword &login) {
  auto plain = [](std::string_view text) {
    return text.find_first_of(std::string_view("\n\r\0", 3)) == std::string_view::npos;
  };
  return !login.protocol.empty() && !login.host.empty() && !login.username.empty() &&
         plain(login.protocol) && plain(login.host) && plain(login.path) && plain(login.username) &&
         plain(login.password) && (login.host.find('/') == std::string::npos);
}

bool checkName(std::string_view name) {
  return !name.empty() && (name.size() <= kLongestName) && (name.front() != '.') &&
         (name.front() != '-') && std::ranges::all_of(name, nameCharacter);
}

std::string nameFor(std::string_view comment, const std::vector<std::string> &names) {
  std::string base;
  if (checkName(comment)) {
    base = comment;
  } else {
    // ssh-add sends a key file's path when the key has no comment of its own.
    auto slash = comment.find_last_of('/');
    auto leaf = (slash == std::string_view::npos) ? comment : comment.substr(slash + 1);
    for (auto character : leaf) {
      base += nameCharacter(character) ? character : '-';
    }
    while (!base.empty() && ((base.front() == '.') || (base.front() == '-'))) {
      base.erase(base.begin());
    }
    base.resize(std::min(base.size(), kLongestName - 4));
    if (base.empty()) {
      base = "key";
    }
  }
  base.resize(std::min(base.size(), kLongestName - 4));

  auto name = base;
  for (unsigned suffix = 2; taken(names, name); ++suffix) {
    name = base + "-" + std::to_string(suffix);
  }
  return name;
}

bool Store::load(const settings::Value &value) {
  keys_.clear();
  passwords_.clear();
  const auto *list = value.isObject() ? value.find("ssh") : nullptr;
  if (!list || !list->isArray()) {
    return false;
  }
  if (const auto *networks = value.find("wireless"); networks && networks->isArray()) {
    for (const auto &entry : networks->asArray()) {
      const auto *ssid = entry.isObject() ? entry.find("ssid") : nullptr;
      const auto *key = entry.isObject() ? entry.find("key") : nullptr;
      const auto *added = entry.isObject() ? entry.find("added") : nullptr;
      KeptWirelessKey network;
      if (ssid && ssid->isString() && fromHex(ssid->asString(), network.ssid) && key &&
          key->isString() && fromHex(key->asString(), network.key)) {
        network.added = (added && added->isInteger()) ? added->asInteger() : 0;
        keepWirelessKey(std::move(network));
      }
    }
  }
  if (const auto *logins = value.find("passwords"); logins && logins->isArray()) {
    for (const auto &entry : logins->asArray()) {
      if (!entry.isObject()) {
        continue;
      }
      auto text = [&](const char *key) {
        const auto *field = entry.find(key);
        return (field && field->isString()) ? field->asString() : std::string();
      };
      const auto *added = entry.find("added");
      KeptPassword login{text("protocol"), text("host"),
                         text("path"),     text("username"),
                         text("password"), (added && added->isInteger()) ? added->asInteger() : 0};
      if (!login.password.empty() && checkLogin(login)) {
        keepPassword(std::move(login));
      }
    }
  }
  for (const auto &entry : list->asArray()) {
    if (!entry.isObject()) {
      continue;
    }
    const auto *name = entry.find("name");
    const auto *secret = entry.find("secret");
    const auto *added = entry.find("added");
    const auto *expires = entry.find("expires");
    const auto *confirm = entry.find("confirm");
    if (!name || !name->isString() || !checkName(name->asString()) || !secret ||
        !secret->isString() || secret->asString().empty() || find(name->asString())) {
      continue;
    }
    KeptKey key{name->asString(), secret->asString()};
    key.added = (added && added->isInteger()) ? added->asInteger() : 0;
    key.expires = (expires && expires->isInteger()) ? expires->asInteger() : 0;
    key.confirm = confirm && confirm->isBoolean() && confirm->asBoolean();
    keys_.push_back(std::move(key));
  }
  return true;
}

settings::Value Store::save() const {
  settings::Value::Array list;
  for (const auto &key : keys_) {
    settings::Value::Object entry{
        {"name", settings::Value(key.name)},
        {"secret", settings::Value(key.secret)},
        {"added", settings::Value(key.added)},
    };
    if (key.expires) {
      entry.emplace_back("expires", settings::Value(key.expires));
    }
    if (key.confirm) {
      entry.emplace_back("confirm", settings::Value(true));
    }
    list.emplace_back(std::move(entry));
  }
  settings::Value::Array logins;
  for (const auto &login : passwords_) {
    logins.emplace_back(settings::Value::Object{
        {"protocol", settings::Value(login.protocol)},
        {"host", settings::Value(login.host)},
        {"path", settings::Value(login.path)},
        {"username", settings::Value(login.username)},
        {"password", settings::Value(login.password)},
        {"added", settings::Value(login.added)},
    });
  }
  // A network's name is bytes, not text, so it is kept in hexadecimal like its key.
  settings::Value::Array networks;
  for (const auto &network : wireless_) {
    networks.emplace_back(settings::Value::Object{
        {"ssid", settings::Value(hex(network.ssid))},
        {"key", settings::Value(hex(network.key))},
        {"added", settings::Value(network.added)},
    });
  }
  return settings::Value(
      settings::Value::Object{{"ssh", settings::Value(std::move(list))},
                              {"passwords", settings::Value(std::move(logins))},
                              {"wireless", settings::Value(std::move(networks))}});
}

bool Store::keepWirelessKey(KeptWirelessKey key) {
  if (key.ssid.empty() || (key.ssid.size() > kLongestSsid) ||
      (key.key.size() != kWirelessKeyBytes)) {
    return false;
  }
  forgetWirelessKey(key.ssid);
  wireless_.push_back(std::move(key));
  return true;
}

bool Store::forgetWirelessKey(const std::vector<uint8_t> &ssid) {
  return std::erase_if(wireless_, [&](const KeptWirelessKey &held) { return held.ssid == ssid; }) !=
         0;
}

const KeptPassword *Store::findPassword(const KeptPassword &request) const {
  const KeptPassword *found = nullptr;
  for (const auto &login : passwords_) {
    if (!filesystem::sameName(login.protocol, request.protocol) ||
        !filesystem::sameName(login.host, request.host) ||
        (!login.path.empty() && (login.path != request.path)) ||
        (!request.username.empty() && (login.username != request.username))) {
      continue;
    }
    // One kept for this very path is closer than one kept for any.
    if (!found || (found->path.empty() && !login.path.empty())) {
      found = &login;
    }
  }
  return found;
}

bool Store::keepPassword(KeptPassword password) {
  if (password.password.empty() || !checkLogin(password)) {
    return false;
  }
  forgetPassword(password);
  passwords_.push_back(std::move(password));
  return true;
}

bool Store::forgetPassword(const KeptPassword &login) {
  return std::erase_if(passwords_, [&](const KeptPassword &held) { return held.same(login); }) != 0;
}

std::vector<std::string> Store::names() const {
  std::vector<std::string> names;
  for (const auto &key : keys_) {
    names.push_back(key.name);
  }
  return names;
}

const KeptKey *Store::find(std::string_view name) const {
  auto found = std::ranges::find_if(
      keys_, [&](const KeptKey &key) { return filesystem::sameName(key.name, name); });
  return (found == keys_.end()) ? nullptr : &*found;
}

bool Store::keep(KeptKey key) {
  if (!checkName(key.name)) {
    return false;
  }
  for (auto &held : keys_) {
    if (filesystem::sameName(held.name, key.name)) {
      held = std::move(key);
      return true;
    }
  }
  keys_.push_back(std::move(key));
  std::ranges::sort(keys_, [](const KeptKey &first, const KeptKey &second) {
    return filesystem::compareNames(first.name, second.name) < 0;
  });
  return true;
}

bool Store::remove(std::string_view name) {
  return std::erase_if(
             keys_, [&](const KeptKey &key) { return filesystem::sameName(key.name, name); }) != 0;
}

bool Store::rename(std::string_view name, std::string_view to) {
  auto *key = const_cast<KeptKey *>(find(name));
  const auto *other = find(to);
  if (!key || !checkName(to) || (other && (other != key))) {
    return false;
  }
  auto renamed = *key;
  renamed.name = to;
  remove(std::string(name));
  return keep(std::move(renamed));
}

bool Store::expire(int64_t now) {
  return std::erase_if(
             keys_, [&](const KeptKey &key) { return key.expires && (key.expires <= now); }) != 0;
}
} // namespace desktop::keys
