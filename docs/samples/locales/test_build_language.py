import contextlib
import io
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import build_language


class BuildLanguageTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.resources = self.root / 'resources'
        self.resources.mkdir()
        (self.resources / 'lang.strings').write_text(
            '"lng_count#one" = "{count} item";\n'
            '"lng_count#other" = "{count} items";\n'
            '"tf_label" = "Label";\n', encoding='utf-8')
        (self.resources / 'cloud_lang.strings').write_text('', encoding='utf-8')
        self.overlay = self.root / 'overlay.json'
        self.output = self.root / 'result_-ru.strings'
        self.base = self.root / 'base.strings'
        self.forms = {'one': 'один {count}', 'few': 'несколько {count}',
                      'many': 'много {count}', 'other': 'другие {count}'}
        self.base.write_text(''.join(f'"lng_count#{key}" = "{value}";\n'
                                     for key, value in self.forms.items()), encoding='utf-8')
        self.original_resources = build_language.RESOURCES
        build_language.RESOURCES = self.resources

    def tearDown(self):
        build_language.RESOURCES = self.original_resources
        self.temp.cleanup()

    def run_builder(self, language='ru', extra=()):
        self.overlay.write_text(json.dumps({'fallback': language, 'strings': {}}), encoding='utf-8')
        self.output = self.root / f'result_-{language}.strings'
        argv = ['build_language.py', str(self.overlay), str(self.output), *extra]
        with patch('sys.argv', argv), contextlib.redirect_stderr(io.StringIO()):
            try:
                build_language.main()
            except SystemExit as error:
                return error.code
        return 0

    def test_russian_outputs_exact_four_forms_from_base(self):
        self.assertEqual(self.run_builder(extra=('--base', str(self.base), '--allow-missing')), 0)
        values = build_language.read_strings(self.output)
        self.assertEqual({form: values[f'lng_count#{form}'] for form in build_language.PLURAL_FORMS['ru']}, self.forms)
        self.assertNotIn('lng_count#zero', values)
        self.assertNotIn('lng_count#two', values)

    def test_missing_russian_category_is_not_copied_from_other(self):
        self.base.write_text(''.join(f'"lng_count#{key}" = "{value}";\n'
                                     for key, value in self.forms.items() if key != 'few'), encoding='utf-8')
        self.assertEqual(self.run_builder(extra=('--base', str(self.base), '--allow-missing')), 2)

    def test_english_does_not_emit_russian_categories(self):
        self.assertEqual(self.run_builder(language='en', extra=('--allow-missing',)), 0)
        values = build_language.read_strings(self.output)
        self.assertEqual(values['lng_count#one'], '{count} item')
        self.assertEqual(values['lng_count#other'], '{count} items')
        self.assertNotIn('lng_count#few', values)

    def test_wrong_locale_category_in_overlay_is_rejected(self):
        self.overlay.write_text(json.dumps({'fallback': 'en', 'strings': {'lng_count#few': 'x'}}), encoding='utf-8')
        argv = ['build_language.py', str(self.overlay), str(self.root / 'result_-en.strings'), '--allow-missing']
        with patch('sys.argv', argv), contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as error:
                build_language.main()
        self.assertEqual(error.exception.code, 2)


if __name__ == '__main__':
    unittest.main()
