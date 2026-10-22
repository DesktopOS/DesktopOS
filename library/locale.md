# Locales

How dates, times and numbers are written and how text is sorted follows one setting, the
`system.region` domain, and one source of conventions, ICU's data (CLDR, as Chromium filters it;
see [the ICU port](../ports/icu/README.md)). Native programs format through
[liblocale](#the-locale-library).

## The region settings

[region.json](locale/region.json) is the schema's source; the build fills its list of locales and
installs it as `/Desktop/Settings/System/Region.schema.json`. The Settings window shows it as
Region.

| Key | Values | Default |
|---|---|---|
| `locale` | a BCP 47 tag the data has, such as `en-US`, `en-GB` or `de-DE` | `en-US` |
| `hourCycle` | `automatic`, `h12` or `h23` | `automatic` |
| `firstDayOfWeek` | `automatic` or a day, `sunday` to `saturday` | `automatic` |
| `measurementSystem` | `automatic`, `metric`, `us` or `uk` | `automatic` |

`automatic` follows the locale. The others change one convention and leave the rest, as Unicode's
locale extension keywords do: they are `hc`, `fw` and `ms` in the identifier liblocale gives ICU,
`en-US-u-fw-mon-hc-h23-ms-metric` for example. There is no setting for separators or grouping of
numbers, which ICU takes only from the locale. `Settings set system.region.locale en-GB` sets a
locale from the command line.

The `locale` key is an `enum` of every locale in ICU's data with a country and no variant, 455 of
them, each titled with its English name in `x-ui-enum-titles`. The Settings window shows it as a
drop-down of the titles (`x-ui-control: "dropdown"`; see [Settings](../apps/settings/README.md)),
and the store refuses a tag the list does not have. `locale-data locales`, a build-machine program
in [generate.cpp](locale/generate.cpp), reads the list from the data the image installs, and
[region-schema.py](../tools/region-schema.py) puts it in the schema.

## The locale library

`liblocale.so` ([locale.h](../user-include/locale/locale.h)) wraps ICU's internationalization
library:

- `Preferences` is the region settings, read from a store of the domain, and `identifier()` is the
  ICU locale they make.
- `Locale` writes times and dates at four lengths (`time`, `date`, `dateTime`), by any ICU skeleton
  (`format`), and numbers (`number`, `integer`); compares UTF-8 strings by the locale's collation,
  optionally ordering digits by value (`compare`); and says which hour cycle, first day of the week
  and measurement system are in effect. Formatters and collators are made when first used and
  kept; one `Locale` may be used from any thread.
- `Locale::system()` reads the settings once; a `Follower` keeps a `Locale` for them and calls back
  when they change, through a [settings watcher](settings.md).

Times are written in local time as the C library reckons it, the zone `TZ` names or else the
system's ([time zones](../services/time.md)): each format is given the offset `localtime_r` finds
for the instant, so liblocale and the C library never disagree about an instant, and ICU's own
zone data is not used. The written forms leave out the zone; `Locale::zone` is the abbreviation
`%Z` writes.

The [shell's clock](../apps/shell/README.md) is written with it.

## Tests

`locale-test` (`meson test locales`) checks liblocale on the build machine over the installed data:
identifiers, every length of time and date in American, German, British and Japanese conventions,
each setting's change, numbers, and collation. The Settings window's titled choices and drop-down
are checked by `ui-test`. `useLocales` checks, on the running system, that the shell's library
reads the installed schema and follows a change to it.
