# Language plugins

A language plugin is a data-only Telegram Desktop `.strings` file, not executable code. It can include `lng_*` (Telegram), `cloud_lng_*` (cloud strings) and `tf_*` (TeleForge and inherited AyuGram). To install one, hold **Shift+Alt** while clicking **Language** in Settings and select the file. Keep the file in a permanent location. Native custom languages take precedence over the legacy `tdata/teleforge/local_locale.json` overlay.

The JSON files here are editable source overlays. Generate complete native plugins from the repository root:

```sh
python3 docs/samples/locales/build_language.py docs/samples/locales/furry-en.json furry_-en.strings
python3 docs/samples/locales/build_language.py docs/samples/locales/femboy-en.json femboy_-en.strings
python3 docs/samples/locales/build_language.py docs/samples/locales/furry-ru.json furry_-ru.strings --base telegram-desktop-ru.strings
python3 docs/samples/locales/build_language.py docs/samples/locales/femboy-ru.json femboy_-ru.strings --base telegram-desktop-ru.strings
```

Use a Russian Telegram Desktop `.strings` export matching this snapshot. The tool rejects missing source keys unless `--allow-missing` is passed; then missing entries use English. Keep the `_-ru.strings` or `_-en.strings` suffix: it selects the plural rules. Overlay authors can set an optional `name` and override any registered key. Unprefixed JSON keys remain shorthand for `tf_*`. Preserve placeholders exactly; the builder checks them.
