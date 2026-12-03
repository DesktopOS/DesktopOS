/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Installed fonts for Skia
 *   Desktop Skia Port
 **********************************************************/
/*
 * Copyright 2017 Google LLC
 *
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */
// Compiled into libskia.so, since SkFontMgr_Custom and the FreeType typefaces it makes are private
// to Skia, and exported in the SDK for Chromium to compile against its own Skia (library/sdk.md):
// it uses only Skia headers both have, ICU and the C++ library. The loader is adapted from Skia's
// SkFontMgr_custom_directory.cpp, which reads one directory; this reads several in order and lets
// the first hold a family and style. The manager adds what SkFontMgr_Custom lacks: every family
// name a font carries, matched without regard to ASCII case, the aliases, fallback order and
// languages each directory's Families.txt gives, a font for a character the requested one has no
// glyph for, and an index that saves reading a directory's fonts at all.
#include "include/core/SkData.h"
#include "include/core/SkFontScanner.h"
#include "include/core/SkFontTypes.h"
#include "include/core/SkStream.h"
#include "include/ports/SkFontScanner_FreeType.h"
#include "src/core/SkOSFile.h"
#include "src/ports/SkFontMgr_custom.h"
#include "src/ports/SkTypeface_FreeType.h"
#include "src/utils/SkOSPath.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <skia/fonts.h>
#include <string>
#include <unicode/uchar.h>
#include <unicode/uloc.h>
#include <unicode/uscript.h>
#include <unordered_map>

namespace desktop::skia {
namespace {

// The ASCII case-folded form names are looked up by.
std::string folded(std::string_view name) {
  std::string result(name);
  for (auto &c : result) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  return result;
}

std::string_view trimmed(std::string_view text) {
  auto first = text.find_first_not_of(" \t\r");
  if (first == std::string_view::npos) {
    return {};
  }
  return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

// What every directory's Families.txt says, merged in the order the directories are read.
struct FamiliesFile {
  // A name and the families to try for it, in order. The first directory to name one keeps it.
  std::map<std::string, std::vector<std::string>, std::less<>> aliases;
  // Families fallback tries first, in order: an earlier directory's ahead of a later one's.
  std::vector<std::string> fallback;
  // A family and the BCP 47 tags its glyphs are drawn for. The first directory to name one keeps
  // it.
  std::map<std::string, std::vector<std::string>, std::less<>> languages;

  // Adds `directory`'s file, if it has one. Its lines are described in fonts/Families.txt.
  void read(const std::string &directory) {
    auto data = SkData::MakeFromFileName(SkOSPath::Join(directory.c_str(), "Families.txt").c_str());
    std::string_view file;
    if (data) {
      file = {static_cast<const char *>(data->data()), data->size()};
    }
    while (!file.empty()) {
      auto end = file.find('\n');
      auto text = trimmed(file.substr(0, end));
      file = end == std::string_view::npos ? std::string_view() : file.substr(end + 1);
      auto space = text.find(' ');
      if (text.empty() || text.front() == '#' || space == std::string_view::npos) {
        continue;
      }
      auto keyword = text.substr(0, space);
      auto rest = text.substr(space + 1);
      if (keyword == "fallback") {
        if (auto family = trimmed(rest); !family.empty()) {
          fallback.emplace_back(family);
        }
        continue;
      }
      auto equals = rest.find('=');
      auto name =
          equals == std::string_view::npos ? std::string_view() : trimmed(rest.substr(0, equals));
      if (name.empty()) {
        continue;
      }
      std::vector<std::string> values;
      for (auto list = rest.substr(equals + 1); !list.empty();) {
        auto comma = list.find(',');
        if (auto value = trimmed(list.substr(0, comma)); !value.empty()) {
          values.emplace_back(value);
        }
        list = comma == std::string_view::npos ? std::string_view() : list.substr(comma + 1);
      }
      if (keyword == "alias") {
        aliases.emplace(folded(name), std::move(values));
      } else if (keyword == "language") {
        languages.emplace(folded(name), std::move(values));
      }
    }
  }
};

bool sameStyle(const SkFontStyle &left, const SkFontStyle &right) {
  return left.weight() == right.weight() && left.width() == right.width() &&
         left.slant() == right.slant();
}

// One style of an installed font: all a typeface needs to be made without opening the file.
struct Face {
  // The file's name in its directory.
  std::string file;
  // The face in the file, with the variable font instance above it, as SkTypeface_File takes it.
  int index = 0;
  SkFontStyle style;
  bool fixedPitch = false;
  std::string family;
};

// What a directory's fonts say about themselves, read from the fonts or from the directory's index.
struct DirectoryFonts {
  // In the order the families are numbered and fallback tries those Families.txt does not name.
  std::vector<Face> faces;
  // The folded names each family goes by other than its own.
  std::map<std::string, std::set<std::string>> names;
};

// Adds the file at `path`, called `file` in its directory, to `fonts`. Says whether it was a font.
bool scanFile(const SkFontScanner *scanner, const std::string &path, const std::string &file,
              DirectoryFonts *fonts) {
  auto stream = SkStream::MakeFromFile(path.c_str());
  int faces = 0;
  if (!stream || !scanner->scanFile(stream.get(), &faces)) {
    return false;
  }

  for (int face = 0; face < faces; ++face) {
    int instances = 0;
    if (!scanner->scanFace(stream.get(), face, &instances)) {
      continue;
    }
    // The names are the face's, the same in every instance, unless an instance has a family of its
    // own.
    SkString named;
    // Instance zero is the face with every axis at its default, which a variable font also names
    // among its instances; it is only a style of its own in a font that names none.
    for (int instance = instances ? 1 : 0; instance <= instances; ++instance) {
      bool fixedPitch = false;
      SkString family;
      SkFontStyle style;
      if (!scanner->scanInstance(stream.get(), face, instance, &family, &style, &fixedPitch,
                                 nullptr, nullptr)) {
        continue;
      }
      auto index = (instance << 16) + face;
      fonts->faces.push_back({file, index, style, fixedPitch, family.c_str()});
      if (family.equals(named)) {
        continue;
      }
      named = family;

      // A font names its family more than once: FreeType reports the legacy family (name ID 1), and
      // a font with more than four styles also carries a typographic one (16), which is what people
      // and settings use, "JetBrainsMono Nerd Font Mono" rather than "JetBrainsMono NFM".
      auto own = folded(family.c_str());
      auto typeface =
          sk_make_sp<SkTypeface_File>(style, fixedPitch, true, family, path.c_str(), index);
      auto *names = typeface->createFamilyNameIterator();
      SkTypeface::LocalizedString name;
      while (names && names->next(&name)) {
        if (auto other = folded(name.fString.c_str()); other != own) {
          fonts->names[family.c_str()].insert(std::move(other));
        }
      }
      if (names) {
        names->unref();
      }
    }
  }
  return true;
}

// The index is text, a line for each thing with its fields separated by tabs: "face", then a Face's
// fields, and "name", a family and another name it goes by. A family name cannot hold a tab or a
// line end in any font this reads.
constexpr const char *kIndexFile = "Index.txt";
constexpr std::string_view kIndexHeader = "DesktopOS font index 1\n";

std::string indexText(const DirectoryFonts &fonts) {
  std::string text(kIndexHeader);
  auto field = [&](std::string_view value, char end = '\t') {
    text += value;
    text += end;
  };
  for (const auto &face : fonts.faces) {
    field("face");
    field(face.file);
    field(std::to_string(face.index));
    field(std::to_string(face.style.weight()));
    field(std::to_string(face.style.width()));
    field(std::to_string(static_cast<int>(face.style.slant())));
    field(face.fixedPitch ? "1" : "0");
    field(face.family, '\n');
  }
  for (const auto &[family, names] : fonts.names) {
    for (const auto &name : names) {
      field("name");
      field(family);
      field(name, '\n');
    }
  }
  return text;
}

bool number(std::string_view text, int *value) {
  auto *end = text.data() + text.size();
  auto [parsed, error] = std::from_chars(text.data(), end, *value);
  return error == std::errc() && parsed == end;
}

// Reads `directory`'s index into `fonts`. Without one, or with one this does not understand, leaves
// `fonts` empty and says no.
bool readIndex(const std::string &directory, DirectoryFonts *fonts) {
  auto data = SkData::MakeFromFileName(SkOSPath::Join(directory.c_str(), kIndexFile).c_str());
  if (!data) {
    return false;
  }
  std::string_view file(static_cast<const char *>(data->data()), data->size());
  if (!file.starts_with(kIndexHeader)) {
    return false;
  }
  file.remove_prefix(kIndexHeader.size());

  // Up to `kFields` fields of `line`, and how many it had.
  static constexpr size_t kFields = 8;
  auto split = [](std::string_view line, std::array<std::string_view, kFields> *fields) {
    size_t count = 0;
    while (count < kFields) {
      auto tab = line.find('\t');
      (*fields)[count++] = line.substr(0, tab);
      if (tab == std::string_view::npos) {
        return count;
      }
      line.remove_prefix(tab + 1);
    }
    return kFields + 1;
  };

  while (!file.empty()) {
    auto end = file.find('\n');
    if (end == std::string_view::npos) {
      *fonts = {};
      return false;
    }
    std::array<std::string_view, kFields> fields;
    auto count = split(file.substr(0, end), &fields);
    file.remove_prefix(end + 1);

    int weight = 0;
    int width = 0;
    int slant = 0;
    Face face;
    if (count == kFields && fields[0] == "face" && number(fields[2], &face.index) &&
        number(fields[3], &weight) && number(fields[4], &width) && number(fields[5], &slant)) {
      face.file = fields[1];
      face.style = SkFontStyle(weight, width, static_cast<SkFontStyle::Slant>(slant));
      face.fixedPitch = fields[6] == "1";
      face.family = fields[7];
      fonts->faces.push_back(std::move(face));
    } else if (count == 3 && fields[0] == "name") {
      fonts->names[std::string(fields[1])].emplace(fields[2]);
    } else {
      *fonts = {};
      return false;
    }
  }
  return true;
}

class Loader : public SkFontMgr_Custom::SystemFontLoader {
public:
  explicit Loader(const std::vector<std::string> &directories) : directories_(directories) {}

  void loadSystemFonts(const SkFontScanner *scanner,
                       SkFontMgr_Custom::Families *families) const override {
    for (const auto &directory : directories_) {
      // Families found before this directory, which hide its copies of their styles.
      auto earlier = families->size();
      auto fonts = read(scanner, directory);
      for (const auto &face : fonts.faces) {
        add(face, directory, earlier, families);
      }
      for (auto &[family, names] : fonts.names) {
        names_[family].merge(names);
      }
    }

    // SkFontMgr_Custom expects at least one family to fall back on.
    if (families->empty()) {
      auto *family = new SkFontStyleSet_Custom(SkString());
      families->push_back().reset(family);
      family->appendTypeface(sk_make_sp<SkTypeface_Empty>());
    }
  }

  // The folded names each family loaded goes by other than its own.
  const std::map<std::string, std::set<std::string>, std::less<>> &names() const { return names_; }

private:
  // `directory`'s index if it has one, and otherwise its fonts, in name order.
  static DirectoryFonts read(const SkFontScanner *scanner, const std::string &directory) {
    DirectoryFonts fonts;
    if (readIndex(directory, &fonts)) {
      return fonts;
    }
    std::vector<std::string> files;
    for (const char *suffix : {".ttf", ".otf", ".ttc"}) {
      SkOSFile::Iter iterator(directory.c_str(), suffix);
      SkString name;
      while (iterator.next(&name, false)) {
        files.emplace_back(name.c_str());
      }
    }
    std::sort(files.begin(), files.end());
    for (const auto &file : files) {
      (void)scanFile(scanner, SkOSPath::Join(directory.c_str(), file.c_str()).c_str(), file,
                     &fonts);
    }
    return fonts;
  }

  static SkFontStyleSet_Custom *find(SkFontMgr_Custom::Families &families, const SkString &name,
                                     int *index) {
    for (int at = 0; at < families.size(); ++at) {
      if (families[at]->getFamilyName().equals(name)) {
        *index = at;
        return families[at].get();
      }
    }
    return nullptr;
  }

  // Whether family `index`, if it was found in an earlier directory, already has `style`.
  static bool hidden(SkFontStyleSet_Custom *family, int index, int earlier,
                     const SkFontStyle &style) {
    if (index >= earlier) {
      return false;
    }
    for (int at = 0; at < family->count(); ++at) {
      SkFontStyle has;
      family->getStyle(at, &has, nullptr);
      if (sameStyle(has, style)) {
        return true;
      }
    }
    return false;
  }

  static void add(const Face &face, const std::string &directory, int earlier,
                  SkFontMgr_Custom::Families *families) {
    SkString family(face.family.c_str());
    int index = 0;
    auto *addTo = find(*families, family, &index);
    if (!addTo) {
      addTo = new SkFontStyleSet_Custom(family);
      index = families->size();
      families->push_back().reset(addTo);
    } else if (hidden(addTo, index, earlier, face.style)) {
      return;
    }
    auto path = SkOSPath::Join(directory.c_str(), face.file.c_str());
    addTo->appendTypeface(sk_make_sp<SkTypeface_File>(face.style, face.fixedPitch, true, family,
                                                      path.c_str(), face.index));
  }

  std::vector<std::string> directories_;
  mutable std::map<std::string, std::set<std::string>, std::less<>> names_;
};

// Whether `typeface` draws in color: COLR layers or paint graphs, or embedded color bitmaps.
bool colored(const SkTypeface &typeface) {
  for (auto tag : {SkSetFourByteTag('C', 'O', 'L', 'R'), SkSetFourByteTag('C', 'B', 'D', 'T'),
                   SkSetFourByteTag('s', 'b', 'i', 'x')}) {
    if (typeface.getTableSize(tag)) {
      return true;
    }
  }
  return false;
}

// Whether the caller asked for emoji presentation, as SkParagraph does for an emoji sequence: the
// "Zsye" script subtag, in "und-Zsye" or any other language tag.
bool emojiPresentation(const char *bcp47[], int count) {
  for (int index = 0; index < count; ++index) {
    std::string_view tag(bcp47[index] ? bcp47[index] : "");
    if (tag.ends_with("Zsye") || tag.find("-Zsye-") != std::string_view::npos) {
      return true;
    }
  }
  return false;
}

// A language with the script and region ICU thinks likeliest filled in: "ja" is Japanese in
// Japanese script in Japan, "zh-HK" Chinese in traditional characters in Hong Kong.
struct Locale {
  std::string language;
  std::string script;
  std::string region;

  // From a BCP 47 tag, or with `icu` an ICU locale ID such as uloc_getDefault gives.
  static Locale of(const char *tag, bool icu = false) {
    char id[ULOC_FULLNAME_CAPACITY] = {};
    char full[ULOC_FULLNAME_CAPACITY] = {};
    auto status = U_ZERO_ERROR;
    if (icu) {
      std::snprintf(id, sizeof(id), "%s", tag);
    } else {
      uloc_forLanguageTag(tag, id, sizeof(id), nullptr, &status);
    }
    uloc_addLikelySubtags(id, full, sizeof(full), &status);
    if (U_FAILURE(status)) {
      return {};
    }
    auto part = [&](int32_t (*get)(const char *, char *, int32_t, UErrorCode *)) {
      char text[ULOC_FULLNAME_CAPACITY] = {};
      auto partStatus = U_ZERO_ERROR;
      get(full, text, sizeof(text), &partStatus);
      return U_SUCCESS(partStatus) ? std::string(text) : std::string();
    };
    return {part(uloc_getLanguage), part(uloc_getScript), part(uloc_getCountry)};
  }

  // How well a font drawn for `font` suits text in this locale: nothing unless the script is the
  // same, then more for the same language and the same region.
  int match(const Locale &font) const {
    if (script.empty() || script != font.script) {
      return 0;
    }
    return 1 + (language == font.language) + (!region.empty() && region == font.region);
  }
};

// Whether `character` is written in `script`, an ISO 15924 code, by its Script_Extensions: U+3001,
// the ideographic comma, is written in Han and kana among others. The codes for a script made of
// others count those: Japanese is Han, hiragana and katakana.
bool writtenIn(SkUnichar character, const std::string &script) {
  std::vector<UScriptCode> parts;
  if (script == "Jpan") {
    parts = {USCRIPT_HAN, USCRIPT_HIRAGANA, USCRIPT_KATAKANA};
  } else if (script == "Kore") {
    parts = {USCRIPT_HAN, USCRIPT_HANGUL};
  } else if (script == "Hans" || script == "Hant" || script == "Hanb") {
    parts = {USCRIPT_HAN, USCRIPT_BOPOMOFO};
  } else {
    UScriptCode code = USCRIPT_INVALID_CODE;
    auto status = U_ZERO_ERROR;
    if (uscript_getCode(script.c_str(), &code, 1, &status) == 1 && U_SUCCESS(status)) {
      parts = {code};
    }
  }
  for (auto part : parts) {
    if (uscript_hasScript(character, part)) {
      return true;
    }
  }
  return false;
}

class Manager : public SkFontMgr_Custom {
public:
  Manager(const Loader &loader, const FamiliesFile &families) : SkFontMgr_Custom(loader) {
    // Each name a family goes by is kept for the first family that carries it.
    for (int index = 0; index < countFamilies(); ++index) {
      SkString primary;
      getFamilyName(index, &primary);
      names_.emplace(folded(primary.c_str()), index);
      if (auto others = loader.names().find(primary.c_str()); others != loader.names().end()) {
        for (const auto &name : others->second) {
          names_.emplace(name, index);
        }
      }
    }

    // An alias stands for the first of its families that is installed, unless a family is
    // installed under its name.
    for (const auto &[alias, targets] : families.aliases) {
      for (const auto &target : targets) {
        if (auto found = names_.find(folded(target)); found != names_.end()) {
          names_.emplace(alias, found->second);
          break;
        }
      }
    }

    std::vector<bool> placed(countFamilies(), false);
    for (const auto &family : families.fallback) {
      if (auto found = names_.find(folded(family));
          found != names_.end() && !placed[found->second]) {
        placed[found->second] = true;
        order_.push_back(found->second);
      }
    }
    for (int index = 0; index < countFamilies(); ++index) {
      if (!placed[index]) {
        order_.push_back(index);
      }
    }

    tags_.resize(countFamilies());
    for (const auto &[family, tags] : families.languages) {
      if (auto found = names_.find(family); found != names_.end()) {
        tags_[found->second] = tags;
      }
    }
  }

protected:
  sk_sp<SkFontStyleSet> onMatchFamily(const char family[]) const override {
    if (auto found = SkFontMgr_Custom::onMatchFamily(family)) {
      return found;
    }
    if (!family) {
      return nullptr;
    }
    auto found = names_.find(folded(family));
    return found == names_.end() ? nullptr : createStyleSet(found->second);
  }

  // `family` is the one that lacked the character, which the caller has already tried. Answers are
  // kept, since a page or a terminal asks for the same few characters over and over, and each
  // answer found anew tries every family in turn.
  sk_sp<SkTypeface> onMatchFamilyStyleCharacter(const char[], const SkFontStyle &style,
                                                const char *bcp47[], int bcp47Count,
                                                SkUnichar character) const override {
    const char *preferred = uloc_getDefault();
    std::string key = std::to_string(character) + ' ' + std::to_string(style.weight()) + ' ' +
                      std::to_string(style.width()) + ' ' + std::to_string(style.slant()) + ' ' +
                      preferred;
    for (int index = 0; index < bcp47Count; ++index) {
      key += ' ';
      key += bcp47[index] ? bcp47[index] : "";
    }
    {
      std::lock_guard lock(answersLock_);
      if (auto found = answers_.find(key); found != answers_.end()) {
        return found->second;
      }
    }

    auto answer = fallback(style, bcp47, bcp47Count, preferred, character);
    std::lock_guard lock(answersLock_);
    if (answers_.size() >= kAnswerLimit) {
      answers_.clear();
    }
    answers_.emplace(std::move(key), answer);
    return answer;
  }

private:
  static constexpr size_t kAnswerLimit = 4096;

  // A font with a glyph for `character` in the style nearest `style`, in fallback order; color
  // fonts first for emoji presentation, which the caller asks for (as SkParagraph does for an
  // emoji sequence) or the character has by default (as HarfBuzz shaping relies on). Among those,
  // the one drawn for the most significant of the caller's languages (bcp47[0] is the least), then
  // for the process's default locale, `preferred`, counting only languages whose script the
  // character is written in; that settles which region's forms a Han character takes. With none of
  // them, the first.
  sk_sp<SkTypeface> fallback(const SkFontStyle &style, const char *bcp47[], int bcp47Count,
                             const char *preferred, SkUnichar character) const {
    std::vector<Locale> wanted;
    auto want = [&](Locale locale) {
      if (writtenIn(character, locale.script)) {
        wanted.push_back(std::move(locale));
      }
    };
    for (int index = bcp47Count - 1; index >= 0; --index) {
      if (bcp47[index]) {
        want(Locale::of(bcp47[index]));
      }
    }
    want(Locale::of(preferred, true));

    const auto &languages = this->languages();
    auto emoji = emojiPresentation(bcp47, bcp47Count) ||
                 u_hasBinaryProperty(character, UCHAR_EMOJI_PRESENTATION);
    for (int pass = emoji ? 0 : 1; pass < 2; ++pass) {
      sk_sp<SkTypeface> first;
      sk_sp<SkTypeface> best;
      size_t bestWanted = wanted.size();
      int bestMatch = 0;
      for (auto index : order_) {
        // Past the first font with the character only one drawn for a language can change the
        // answer, so the others need not be opened to ask.
        if (first && languages[index].empty()) {
          continue;
        }
        auto set = createStyleSet(index);
        auto typeface = set ? set->matchStyle(style) : nullptr;
        if (!typeface || (pass == 0 && !colored(*typeface)) ||
            !typeface->unicharToGlyph(character)) {
          continue;
        }
        if (!first) {
          first = typeface;
        }
        for (size_t at = 0; at < wanted.size() && at <= bestWanted; ++at) {
          int match = 0;
          for (const auto &language : languages[index]) {
            match = std::max(match, wanted[at].match(language));
          }
          if (match) {
            if (at < bestWanted || match > bestMatch) {
              best = typeface;
              bestWanted = at;
              bestMatch = match;
            }
            break;
          }
        }
      }
      if (best || first) {
        return best ? best : first;
      }
    }
    return nullptr;
  }

  // Every name a family is found by, folded: its own, and its aliases.
  std::map<std::string, int, std::less<>> names_;
  // The families in the order fallback tries them.
  std::vector<int> order_;
  // The language tags each family's glyphs are drawn for, by family, and the locales they are, made
  // when fallback first needs them: filling in a locale reads ICU's data, which a program may only
  // have told ICU where to find after making its font manager.
  std::vector<std::vector<std::string>> tags_;
  mutable std::once_flag languagesMade_;
  mutable std::vector<std::vector<Locale>> languages_;

  const std::vector<std::vector<Locale>> &languages() const {
    std::call_once(languagesMade_, [this] {
      languages_.resize(tags_.size());
      for (size_t index = 0; index < tags_.size(); ++index) {
        for (const auto &tag : tags_[index]) {
          languages_[index].push_back(Locale::of(tag.c_str()));
        }
      }
    });
    return languages_;
  }

  mutable std::mutex answersLock_;
  mutable std::unordered_map<std::string, sk_sp<SkTypeface>> answers_;
};
} // namespace

sk_sp<SkFontMgr> makeFontManager(const std::vector<std::string> &directories) {
  FamiliesFile families;
  for (const auto &directory : directories) {
    families.read(directory);
  }
  return sk_make_sp<Manager>(Loader(directories), families);
}

bool writeFontIndex(const std::vector<std::string> &paths, const std::string &output) {
  auto fileName = [](const std::string &path) { return path.substr(path.rfind('/') + 1); };
  auto sorted = paths;
  std::sort(sorted.begin(), sorted.end(), [&](const std::string &left, const std::string &right) {
    return fileName(left) < fileName(right);
  });

  auto scanner = SkFontScanner_Make_FreeType();
  DirectoryFonts fonts;
  for (const auto &path : sorted) {
    if (!scanFile(scanner.get(), path, fileName(path), &fonts)) {
      return false;
    }
  }

  auto text = indexText(fonts);
  auto *file = std::fopen(output.c_str(), "wb");
  if (!file) {
    return false;
  }
  auto written = std::fwrite(text.data(), 1, text.size(), file) == text.size();
  return std::fclose(file) == 0 && written;
}
} // namespace desktop::skia
