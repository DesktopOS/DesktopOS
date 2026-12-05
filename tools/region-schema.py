#!/usr/bin/env python3
"""Fill the system.region schema's list of locales.

    region-schema.py <template> <locales> <output>

<template> is library/locale/region.json, whose `locale` property has an empty `enum` and
`x-ui-enum-titles`. <locales> is what `locale-data locales` prints: a BCP 47 tag, a tab and the
locale's English name per line. The output is the template with both lists filled, in that order.
See library/locale.md.
"""

import json
import sys

template, listing, output = sys.argv[1:4]
with open(template, encoding="utf-8") as source:
    schema = json.load(source)
tags, names = [], []
with open(listing, encoding="utf-8") as source:
    for line in source:
        tag, name = line.rstrip("\n").split("\t")
        tags.append(tag)
        names.append(name)
locale = schema["properties"]["locale"]
if locale["default"] not in tags:
    raise SystemExit(f"region-schema.py: the default locale {locale['default']} is not installed")
locale["enum"] = tags
locale["x-ui-enum-titles"] = names
with open(output, "w", encoding="utf-8") as target:
    json.dump(schema, target, ensure_ascii=False, indent=2)
    target.write("\n")
