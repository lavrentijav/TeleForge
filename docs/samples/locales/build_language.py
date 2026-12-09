#!/usr/bin/env python3
"""Build a native Telegram Desktop language from a TeleForge JSON overlay."""
import argparse
import json
import re
from pathlib import Path

RESOURCES = Path(__file__).resolve().parents[3] / 'Telegram/Resources/langs'
TOKEN = re.compile(r'\s+|//[^\n]*|/\*.*?\*/|"([A-Za-z0-9_#]+)"\s*=\s*("(?:[^"\\]|\\.)*")\s*;', re.S)
TAGS = re.compile(r'\{\w+\}')
LIMIT = 1024 * 1024
PLURAL_FORMS = {'en': ('one', 'other'), 'ru': ('one', 'few', 'many', 'other')}
PLURAL_CATEGORIES = ('zero', 'one', 'two', 'few', 'many', 'other')


def read_strings(path):
    text = path.read_text(encoding='utf-8-sig')
    values = {}
    offset = 0
    while offset < len(text):
        token = TOKEN.match(text, offset)
        if not token:
            raise ValueError(f'{path}:{text.count(chr(10), 0, offset) + 1}: invalid .strings syntax')
        offset = token.end()
        key, value = token.groups()
        if key:
            if key in values:
                raise ValueError(f'{path}: duplicate key {key}')
            values[key] = re.sub(r'\\([\\"n])', lambda m: '\n' if m[1] == 'n' else m[1], value[1:-1])
    return values


def unique_object(items):
    values = {}
    for key, value in items:
        if key in values:
            raise ValueError(f'duplicate JSON key {key}')
        values[key] = value
    return values


def quote(value):
    return '"' + value.replace('\\', '\\\\').replace('"', '\\"').replace('\n', '\\n') + '"'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('overlay', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--base', type=Path, help='native .strings for the fallback language (required for Russian)')
    parser.add_argument('--allow-missing', action='store_true', help='use bundled English for missing base translations')
    args = parser.parse_args()
    try:
        pack = json.loads(args.overlay.read_text(encoding='utf-8-sig'), object_pairs_hook=unique_object)
        language = pack['fallback']
        if language not in ('en', 'ru') or not args.output.name.endswith(f'_-{language}.strings'):
            raise ValueError('expected an en/ru fallback and matching output suffix _-en.strings or _-ru.strings')
        if language == 'ru' and not args.base:
            raise ValueError('Russian output requires --base with a Telegram Desktop Russian .strings export')
        original = read_strings(RESOURCES / 'lang.strings') | read_strings(RESOURCES / 'cloud_lang.strings')
        known = dict(original)
        plural_groups = {}
        for key, value in original.items():
            if '#' in key:
                group, form = key.rsplit('#', 1)
                if form not in PLURAL_CATEGORIES:
                    raise ValueError(f'invalid Telegram plural category in known key: {key}')
                plural_groups.setdefault(group, set()).add(form)
        for group in plural_groups:
            for form in PLURAL_CATEGORIES:
                known.setdefault(f'{group}#{form}', original.get(f'{group}#other', original.get(f'{group}#one', '')))
        base = read_strings(args.base) if args.base else {}
        overlay = {}
        for raw, value in pack['strings'].items():
            key = raw if raw.startswith(('tf_', 'lng_', 'cloud_lng_')) else 'tf_' + raw
            if key in overlay or key not in known or not isinstance(value, str):
                raise ValueError(f'unknown, duplicate or non-text overlay key: {raw}')
            overlay[key] = value
        if 'name' in pack:
            overlay['lng_language_name'] = pack['name']
        for raw_key in overlay:
            if '#' in raw_key:
                group, form = raw_key.rsplit('#', 1)
                if form not in PLURAL_CATEGORIES or group not in plural_groups:
                    raise ValueError(f'unknown plural key: {raw_key}')
                if form not in PLURAL_FORMS[language]:
                    raise ValueError(f'plural category #{form} is not valid for {language}: {raw_key}')
        missing = original.keys() - base.keys() - overlay.keys() if args.base else set()
        if missing and not args.allow_missing:
            raise ValueError(f'{len(missing)} untranslated keys in base/overlay (e.g. {", ".join(sorted(missing)[:5])})')
        values = original | {k: v for k, v in base.items() if k in known} | overlay
        # A category is never synthesized by copying another category's wording.
        # Non-English forms have no honest English counterpart: require that the
        # selected locale's base or overlay provides each one.
        for group in plural_groups:
            for form in PLURAL_FORMS[language]:
                key = f'{group}#{form}'
                if key not in values:
                    raise ValueError(f'missing required {language} plural form: {key}')
            for form in PLURAL_CATEGORIES:
                key = f'{group}#{form}'
                if form not in PLURAL_FORMS[language]:
                    values.pop(key, None)
        for key, value in values.items():
            if set(TAGS.findall(value)) != set(TAGS.findall(known[key])):
                raise ValueError(f'placeholder mismatch: {key}')
        text = ''.join(f'"{key}" = {quote(value)};\n' for key, value in sorted(values.items()))
        data = text.encode('utf-8')
        if len(data) > LIMIT:
            raise ValueError('output exceeds the native language file size limit (1 MiB)')
        args.output.write_bytes(data)
        print(f'{args.output}: {len(values)} keys ({len(missing)} using English fallback from missing base translations)')
    except (OSError, ValueError, KeyError, TypeError) as error:
        parser.error(str(error))


if __name__ == '__main__':
    main()
