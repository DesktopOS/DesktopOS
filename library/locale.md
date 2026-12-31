# Locales

How dates, times and numbers are written and how text is sorted follows one setting, the
`system.region` domain, and one source of conventions, ICU's data (CLDR, as Chromium filters it;
see [the ICU port](../ports/icu/README.md)). Native programs format through
[liblocale](#the-locale-library); the C library's locales are made from the same data at build
time ([the C library](#the-c-library)).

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
  optionally ordering digits by value (`compare`); changes a text's capitals (`capitalize`); and says
  which hour cycle, first day of the week and measurement system are in effect. Formatters and collators are made when first used and
  kept; one `Locale` may be used from any thread.
- `Locale::system()` reads the settings once; a `Follower` keeps a `Locale` for them and calls back
  when they change, through a [settings watcher](settings.md).

Times are written in local time as the C library reckons it, the zone `TZ` names or else the
system's ([time zones](../services/time.md)): each format is given the offset `localtime_r` finds
for the instant, so liblocale and the C library never disagree about an instant, and ICU's own
zone data is not used. The written forms leave out the zone; `Locale::zone` is the abbreviation
`%Z` writes.

The [shell's clock](../apps/shell/README.md) is written with it, and the
[file browser](ui/files.md#browsing) sorts names and writes sizes and times with it, so `libui.so`
links it and ICU's internationalization library.

## The C library

The C library's locales come from the same data, in glibc's format, which mlibc reads.

### The archive

`locale-data archive` writes `/Desktop/Data/Locales/locale-archive`, a glibc
locale archive holding `LC_TIME`, `LC_NUMERIC`, `LC_MONETARY`, `LC_MESSAGES`, `LC_PAPER`,
`LC_MEASUREMENT`, `LC_NAME`, `LC_ADDRESS`, `LC_TELEPHONE` and `LC_IDENTIFICATION` for each locale
the region settings offer. mlibc maps it, so every process shares its pages. Each locale is there
under ICU's name for it (`de_DE`, `zh_Hans_CN`), under its language and country alone when that is
the likely meaning (`zh_CN`), and under each name again with `@h12` and `@h23`, whose `LC_TIME`
follows that hour cycle. A category two locales share is stored once.

What each category holds, from ICU:

- `LC_TIME`: the format-context day and month names, abbreviated and wide, and the AM and PM
  markers. `%c`, `%x`, `%X` and `%r` are the patterns ICU gives the skeletons `yMMMEdjms`, `yMd`,
  `jms` and `hms`, written as strftime formats: `h:mm:ss a` becomes `%-I:%M:%S %p`. There are no
  eras or alternative digits.
- `LC_NUMERIC`: the decimal and grouping separators and grouping sizes, as the locale writes Latin
  digits, since the C library writes nothing else.
- `LC_MONETARY`: the currency of the locale's country, its symbol and international code, its
  fraction digits, and whether the symbol goes before the number and is spaced from it, from the
  locale's currency pattern. Signs go before the number and the symbol.
- `LC_PAPER` and `LC_MEASUREMENT`: the country's paper size and measurement system.
- `LC_MESSAGES` is English in every locale (`^[+1yY]`, `^[-0nN]`, yes, no), and `LC_NAME`,
  `LC_ADDRESS`, `LC_TELEPHONE` and `LC_IDENTIFICATION` carry glibc's generic formats with the
  locale's own country and language names.

`LC_CTYPE` is the C locale's UTF-8 in every locale ([text](text.md#utf-8-in-the-c-library)).
`LC_COLLATE` is too, except that in a named locale `strcoll`, `strxfrm`, `wcscoll` and `wcsxfrm`,
and their `_l` forms, collate with ICU's collator for the locale's language and territory
([collate.cpp](base/mlibc/collate.cpp)). The C library loads `libicui18n.so` the first time a
program collates in a named locale, so one that never does never maps ICU.

### Names

`setlocale` accepts `C`, `POSIX`, and any name whose codeset is UTF-8, however it is
spelled. A UTF-8 name the archive has selects that locale; a name with the language `C` or `POSIX`
(`C.UTF-8`), or one the archive lacks, selects the C locale's conventions under the name given, so
a name ssh forwards from elsewhere never fails. A name with another codeset, or none, fails, since
no locale here is anything but UTF-8. `setlocale` reports the name it was given.

### The system's locale

`setlocale(category, "")` reads `LC_ALL`, the category's own variable, and
`LANG`, as POSIX has it. With `LANG` unset or empty it takes the system's locale: the region
settings' `locale` and hour cycle as a name, `de_DE.UTF-8` or `en_US.UTF-8@h23`, which the Time
service publishes on the page with the time zone ([time zones](../services/time.md#the-systems-zone)).
The session environment leaves `LANG` unset and sets `LC_CTYPE=C.UTF-8`, which programs that look
for UTF-8 in the variables rather than the codeset read. A program reads the locale when it calls
`setlocale`; unlike the time zone, a change to the settings reaches programs started afterward.
The first day of the week and the measurement system do not reach the C library: no category mlibc
reads carries them.

## Tests

`locale-test` (`meson test locales`) checks liblocale on the build machine over the installed data:
identifiers, every length of time and date in American, German, British and Japanese conventions,
each setting's change, numbers, collation and capitals. The Settings window's titled choices and drop-down
are checked by `ui-test`. `useLocales` checks, on the running system, that liblocale reads the
installed schema and follows a change to it; that the C library's named locales have their names,
formats, separators and currency, collate as ICU does through `strcoll`, `strxfrm` and `wcscoll`,
and follow an hour cycle; that a name the archive lacks gets the C locale's conventions; and that
`setlocale(LC_ALL, "")` follows the region settings.
