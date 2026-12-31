/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Regional conventions
 *   Desktop Locale Library
 **********************************************************/
#include <locale/locale.h>

#include <map>
#include <mutex>
#include <unicode/calendar.h>
#include <unicode/coll.h>
#include <unicode/dtptngen.h>
#include <unicode/locid.h>
#include <unicode/numberformatter.h>
#include <unicode/simpletz.h>
#include <unicode/smpdtfmt.h>
#include <unicode/uchar.h>
#include <unicode/ulocdata.h>
#include <unicode/unistr.h>

// Formatting and collation with ICU's C++ API, over the installed data (ports/icu). Uses nothing of
// the settings library, so the build machine compiles it for locale-test; region.cpp reads the
// settings. See library/locale.md.
namespace desktop::locale {
namespace {

std::string utf8(const icu::UnicodeString &text) {
  std::string into;
  text.toUTF8String(into);
  return into;
}

constexpr const char *kWeekdays[] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};

// The skeletons each length asks for. j is the hour in the cycle in effect, which the locale's hc
// keyword chooses when the preferences name one.
const char *timeSkeleton(Length length) { return length == Length::kShort ? "jm" : "jms"; }

const char *dateSkeleton(Length length) {
  switch (length) {
  case Length::kShort:
    return "yMd";
  case Length::kMedium:
    return "yMMMd";
  case Length::kLong:
    return "yMMMMd";
  case Length::kFull:
    return "yMMMMEEEEd";
  }
  return "yMd";
}

} // namespace

std::string Preferences::identifier() const {
  std::string keywords;
  if (firstDayOfWeek >= 0 && firstDayOfWeek < 7) {
    keywords += std::string("-fw-") + kWeekdays[firstDayOfWeek];
  }
  if (hourCycle != HourCycle::kAutomatic) {
    keywords += hourCycle == HourCycle::k12 ? "-hc-h12" : "-hc-h23";
  }
  switch (measurement) {
  case Measurement::kMetric:
    keywords += "-ms-metric";
    break;
  case Measurement::kUnitedStates:
    keywords += "-ms-ussystem";
    break;
  case Measurement::kBritish:
    keywords += "-ms-uksystem";
    break;
  case Measurement::kAutomatic:
    break;
  }
  return keywords.empty() ? tag : tag + "-u" + keywords;
}

struct Locale::Impl {
  explicit Impl(const Preferences &chosen) : preferences(chosen) {
    UErrorCode status = U_ZERO_ERROR;
    locale = icu::Locale::forLanguageTag(preferences.identifier(), status);
    if (U_FAILURE(status) || locale.isBogus()) {
      locale = icu::Locale::getUS();
    }
  }

  // A date format for `skeleton`, made once, set to the offset the C library gives `instant`.
  icu::SimpleDateFormat *formatFor(std::string_view skeleton, time_t instant) {
    struct tm local{};
    long offset = localtime_r(&instant, &local) ? local.tm_gmtoff : 0;

    auto &kept = formats[std::string(skeleton)];
    if (!kept.format) {
      UErrorCode status = U_ZERO_ERROR;
      if (!generator) {
        generator.reset(icu::DateTimePatternGenerator::createInstance(locale, status));
      }
      if (!generator || U_FAILURE(status)) {
        return nullptr;
      }
      auto pattern =
          generator->getBestPattern(icu::UnicodeString::fromUTF8(icu::StringPiece(
                                        skeleton.data(), static_cast<int32_t>(skeleton.size()))),
                                    status);
      kept.format = std::make_unique<icu::SimpleDateFormat>(pattern, locale, status);
      if (U_FAILURE(status)) {
        kept.format.reset();
        return nullptr;
      }
      kept.offset = offset + 1;
    }
    if (kept.offset != offset) {
      kept.format->adoptTimeZone(
          new icu::SimpleTimeZone(static_cast<int32_t>(offset * 1000), u"local"));
      kept.offset = offset;
    }
    return kept.format.get();
  }

  struct Kept {
    std::unique_ptr<icu::SimpleDateFormat> format;
    long offset = 0;
  };

  Preferences preferences;
  icu::Locale locale;

  // Guards everything below: ICU's formatters and generator are not for more than one thread at a
  // time. Collators are, once made.
  std::mutex lock;
  std::unique_ptr<icu::DateTimePatternGenerator> generator;
  std::map<std::string, Kept, std::less<>> formats;
  std::unique_ptr<icu::Collator> collators[2];
};

Locale::Locale(const Preferences &preferences) : impl_(std::make_shared<Impl>(preferences)) {}

const Preferences &Locale::preferences() const { return impl_->preferences; }

bool Locale::twentyFourHour() const {
  switch (impl_->preferences.hourCycle) {
  case HourCycle::k12:
    return false;
  case HourCycle::k24:
    return true;
  case HourCycle::kAutomatic:
    break;
  }
  std::lock_guard guard(impl_->lock);
  UErrorCode status = U_ZERO_ERROR;
  if (!impl_->generator) {
    impl_->generator.reset(icu::DateTimePatternGenerator::createInstance(impl_->locale, status));
  }
  if (!impl_->generator || U_FAILURE(status)) {
    return false;
  }
  auto cycle = impl_->generator->getDefaultHourCycle(status);
  return U_SUCCESS(status) && (cycle == UDAT_HOUR_CYCLE_23 || cycle == UDAT_HOUR_CYCLE_24);
}

int Locale::firstDayOfWeek() const {
  if (impl_->preferences.firstDayOfWeek >= 0 && impl_->preferences.firstDayOfWeek < 7) {
    return impl_->preferences.firstDayOfWeek;
  }
  UErrorCode status = U_ZERO_ERROR;
  std::unique_ptr<icu::Calendar> calendar(icu::Calendar::createInstance(impl_->locale, status));
  if (!calendar || U_FAILURE(status)) {
    return 0;
  }
  return static_cast<int>(calendar->getFirstDayOfWeek(status)) - UCAL_SUNDAY;
}

Measurement Locale::measurement() const {
  if (impl_->preferences.measurement != Measurement::kAutomatic) {
    return impl_->preferences.measurement;
  }
  UErrorCode status = U_ZERO_ERROR;
  auto system = ulocdata_getMeasurementSystem(impl_->locale.getName(), &status);
  if (U_FAILURE(status)) {
    return Measurement::kMetric;
  }
  return system == UMS_US   ? Measurement::kUnitedStates
         : system == UMS_UK ? Measurement::kBritish
                            : Measurement::kMetric;
}

std::string Locale::format(time_t instant, std::string_view skeleton) const {
  std::lock_guard guard(impl_->lock);
  auto *format = impl_->formatFor(skeleton, instant);
  if (!format) {
    return {};
  }
  icu::UnicodeString text;
  format->format(static_cast<UDate>(instant) * 1000.0, text);
  return utf8(text);
}

std::string Locale::time(time_t instant, Length length) const {
  return format(instant, timeSkeleton(length));
}

std::string Locale::date(time_t instant, Length length) const {
  return format(instant, dateSkeleton(length));
}

std::string Locale::dateTime(time_t instant, Length date, Length time) const {
  return format(instant, std::string(dateSkeleton(date)) + timeSkeleton(time));
}

std::string Locale::zone(time_t instant) {
  struct tm local{};
  if (!localtime_r(&instant, &local) || !local.tm_zone) {
    return {};
  }
  return local.tm_zone;
}

std::string Locale::number(double value, int fractionDigits) const {
  UErrorCode status = U_ZERO_ERROR;
  auto formatter = icu::number::NumberFormatter::withLocale(impl_->locale);
  auto text = fractionDigits >= 0
                  ? formatter.precision(icu::number::Precision::fixedFraction(fractionDigits))
                        .formatDouble(value, status)
                  : formatter.formatDouble(value, status);
  return U_SUCCESS(status) ? text.toString(status).toUTF8String<std::string>() : std::string();
}

std::string Locale::integer(int64_t value) const {
  UErrorCode status = U_ZERO_ERROR;
  auto text = icu::number::NumberFormatter::withLocale(impl_->locale).formatInt(value, status);
  return U_SUCCESS(status) ? text.toString(status).toUTF8String<std::string>() : std::string();
}

int Locale::compare(std::string_view a, std::string_view b, bool numeric) const {
  icu::Collator *collator;
  {
    std::lock_guard guard(impl_->lock);
    auto &kept = impl_->collators[numeric ? 1 : 0];
    if (!kept) {
      UErrorCode status = U_ZERO_ERROR;
      kept.reset(icu::Collator::createInstance(impl_->locale, status));
      if (kept && numeric) {
        kept->setAttribute(UCOL_NUMERIC_COLLATION, UCOL_ON, status);
      }
      if (U_FAILURE(status)) {
        kept.reset();
      }
    }
    collator = kept.get();
  }
  if (!collator) {
    return a.compare(b) < 0 ? -1 : a == b ? 0 : 1;
  }
  UErrorCode status = U_ZERO_ERROR;
  auto order =
      collator->compareUTF8(icu::StringPiece(a.data(), static_cast<int32_t>(a.size())),
                            icu::StringPiece(b.data(), static_cast<int32_t>(b.size())), status);
  return order == UCOL_LESS ? -1 : order == UCOL_GREATER ? 1 : 0;
}

std::string Locale::capitalize(std::string_view text, Capitals capitals) const {
  auto whole = icu::UnicodeString::fromUTF8(
      icu::StringPiece(text.data(), static_cast<int32_t>(text.size())));
  if (capitals == Capitals::kAll) {
    return utf8(whole.toUpper(impl_->locale));
  }
  whole.toLower(impl_->locale);
  if (capitals == Capitals::kNone) {
    return utf8(whole);
  }
  icu::UnicodeString result;
  bool within = false, first = true;
  for (int32_t at = 0; at < whole.length(); at = whole.moveIndex32(at, 1)) {
    auto character = whole.char32At(at);
    if (u_isalpha(character) && !within && first) {
      // The locale's capital, as a Turkish dotted I, but for the few letters whose capital at the
      // start of a word is another, or is none.
      auto capital = icu::UnicodeString(character).toUpper(impl_->locale);
      if (u_totitle(character) != u_toupper(character) || capital.countChar32() != 1) {
        capital = icu::UnicodeString(u_totitle(character));
      }
      result.append(capital);
      first = capitals == Capitals::kWords;
    } else {
      result.append(character);
    }
    constexpr UChar32 kApostrophe = 0x2019;
    auto type = u_charType(character);
    within =
        u_isalnum(character) ||
        (within && (type == U_NON_SPACING_MARK || character == '\'' || character == kApostrophe));
  }
  return utf8(result);
}

} // namespace desktop::locale
