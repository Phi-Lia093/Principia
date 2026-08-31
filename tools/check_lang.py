#!/usr/bin/env python3
"""Verify the i18n key tables stay consistent.

Hard failures (exit 1):
  1. every T("key") used in src/**/*.c / src/ui/*.cpp exists in lang/en_us.lang
     AND in the built-in English table in src/core/lang.c (otherwise a
     non-English user - or a missing lang file - would see a raw key);
  2. lang/en_us.lang and the built-in table hold the same key set (they are
     the canonical list; translators edit the .lang file).

Warnings only (translations may lag or drift):
  * any bundled lang/<code>.lang (all files except en_us.lang) whose keys are
    missing from, or extra to, en_us.lang.

Run:  python3 tools/check_lang.py   (also part of `make test`)
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KEY = re.compile(r'[a-zA-Z0-9_]+')


def src_used_keys():
    keys = set()
    for f in sorted((ROOT / 'src').rglob('*')):
        if f.suffix not in ('.c', '.cpp'):
            continue
        keys.update(re.findall(r'T\("([a-zA-Z0-9_]+)"\)', f.read_text(errors='replace')))
    return keys


def builtin_keys():
    txt = (ROOT / 'src' / 'core' / 'lang.c').read_text(errors='replace')
    return set(re.findall(r'^\s*\{\s*"([a-zA-Z0-9_]+)"\s*,', txt, re.M))


def langfile_keys(name):
    keys = set()
    for line in (ROOT / 'lang' / name).read_text(errors='replace').splitlines():
        line = line.split('#', 1)[0].strip()
        if ':' not in line:
            continue
        key = line.split(':', 1)[0].strip()
        if KEY.fullmatch(key):
            keys.add(key)
    return keys


def main():
    used = src_used_keys()
    en = langfile_keys('en_us.lang')
    builtin = builtin_keys()

    fails = 0
    for k in sorted(used - en):
        print(f'MISSING in lang/en_us.lang: T("{k}")')
        fails += 1
    for k in sorted(used - builtin):
        print(f'MISSING in built-in table (src/core/lang.c): T("{k}")')
        fails += 1
    for k in sorted(en - builtin):
        print(f'en_us.lang key not in built-in table: {k}')
        fails += 1
    for k in sorted(builtin - en):
        print(f'built-in table key not in lang/en_us.lang: {k}')
        fails += 1

    # Any bundled translation file is checked against the canonical list;
    # adding a new language (e.g. fr_fr.lang) needs no change here.
    for lf in sorted((ROOT / 'lang').glob('*.lang')):
        if lf.name == 'en_us.lang':
            continue
        kk = langfile_keys(lf.name)
        for k in sorted(kk - en):
            print(f'note: {lf.name} has key not in en_us.lang: {k}')

    print('check_lang: OK' if fails == 0 else f'check_lang: {fails} problem(s)')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
