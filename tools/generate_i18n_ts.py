#!/usr/bin/env python3
"""Generate the web UI's translation catalog from tools/i18n_catalog.json.

ONE SOURCE OF TRUTH. The same JSON already generates
src/i18n_catalog.hpp (via generate_i18n.ps1) for the classic client. Keeping
a second, hand-maintained catalog in TypeScript is how the two front ends end
up disagreeing about what a word means -- which is the same class of bug the
generated bridge types exist to prevent.

Regenerate with:  python tools/generate_i18n_ts.py
Verify with:      python tools/generate_i18n_ts.py --check
"""

import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(ROOT, "tools", "i18n_catalog.json")
TARGET = os.path.join(ROOT, "ui", "src", "i18n", "catalog.ts")

HEADER = """// GENERATED FILE -- DO NOT EDIT.
//
// Produced by tools/generate_i18n_ts.py from tools/i18n_catalog.json -- the
// same document that generates src/i18n_catalog.hpp for the classic client, so
// the two front ends cannot drift about what a word means.
//
// Regenerate with:  python tools/generate_i18n_ts.py
// Verify with:      python tools/generate_i18n_ts.py --check

"""


# Writes the words of every language as TypeScript.
def render(catalog: dict) -> str:
    languages = catalog["languages"]
    entries = catalog["entries"]
    codes = [language["code"] for language in languages]

    out = [HEADER]
    out.append("/** The languages the catalog carries, in the order the picker shows them. */\n")
    out.append("export const LANGUAGES = [\n")
    for language in languages:
        out.append(
            "  { code: %s, name: %s },\n"
            % (json.dumps(language["code"]), json.dumps(language["name"]))
        )
    out.append("] as const;\n\n")
    out.append("export type LanguageCode = (typeof LANGUAGES)[number]['code'];\n\n")

    out.append("/** Every key the launcher can translate. */\n")
    out.append("export type MessageKey =\n")
    for key in sorted(entries):
        out.append("  | %s\n" % json.dumps(key))
    out.append(";\n\n")

    out.append(
        "/**\n"
        " * key -> language -> text.\n"
        " *\n"
        " * Keyed by message first so a missing translation is one lookup away from\n"
        " * its English original -- see `translate()` in i18n.tsx, which falls back\n"
        " * to English rather than printing the key at a player.\n"
        " */\n"
    )
    out.append("export const MESSAGES: Record<MessageKey, Partial<Record<LanguageCode, string>>> = {\n")
    for key in sorted(entries):
        out.append("  %s: {\n" % json.dumps(key))
        for code in codes:
            text = entries[key].get(code)
            if text:
                out.append("    %s: %s,\n" % (code, json.dumps(text, ensure_ascii=False)))
        out.append("  },\n")
    out.append("};\n")
    return "".join(out)


# Writes the file, or with --check only says whether it is up to date.
def main() -> int:
    with open(SOURCE, encoding="utf-8") as handle:
        catalog = json.load(handle)
    rendered = render(catalog)

    if "--check" in sys.argv:
        try:
            with open(TARGET, encoding="utf-8") as handle:
                current = handle.read()
        except OSError:
            print("i18n: %s is missing; run tools/generate_i18n_ts.py" % TARGET)
            return 1
        if current != rendered:
            print("i18n: %s is out of date; run tools/generate_i18n_ts.py" % TARGET)
            return 1
        return 0

    os.makedirs(os.path.dirname(TARGET), exist_ok=True)
    with open(TARGET, "w", encoding="utf-8") as handle:
        handle.write(rendered)
    print("i18n: wrote %d keys to %s" % (len(catalog["entries"]), TARGET))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
