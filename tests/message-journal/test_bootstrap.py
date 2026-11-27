import pathlib
import re
import sqlite3
import subprocess
import tempfile
import unittest

from test_schema import ROOT, columns

SOURCE = ROOT / 'Telegram/SourceFiles'


class BootstrapTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(build.cleanup)
        cls.runner = pathlib.Path(build.name) / 'bootstrap'
        sqlite = pathlib.Path(build.name) / 'sqlite3.o'
        subprocess.run([
            'cc', '-c', str(SOURCE / 'tfc/libs/sqlite/sqlite3.c'), '-o', str(sqlite),
        ], check=True)
        subprocess.run([
            'c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-I', str(SOURCE),
            str(pathlib.Path(__file__).with_name('bootstrap_main.cpp')),
            str(sqlite), '-pthread', '-ldl', '-lm', '-o', str(cls.runner),
        ], check=True)

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = pathlib.Path(tmp.name) / 'messages.sqlite'
        self.db = sqlite3.connect(self.path)
        self.addCleanup(self.db.close)
        self.db.execute('PRAGMA journal_mode=WAL')
        for table in ('EditedMessage', 'DeletedMessage', 'MessageMutationJournal'):
            key = 'id' if table == 'MessageMutationJournal' else 'fakeId'
            definitions = {'eventId': 'TEXT NOT NULL UNIQUE',
                           'fakeId': 'INTEGER', 'kind': 'INTEGER'}
            definitions[key] = 'INTEGER PRIMARY KEY AUTOINCREMENT'
            self.db.execute(f'CREATE TABLE {table} (' + ','.join(
                f'{c} {definitions.get(c, "BLOB")}' for c in columns(table)) + ')')

    def call(self, command, success=True):
        # Every invocation opens a new connection in a fresh process.
        result = subprocess.run([self.runner, self.path, command],
                                capture_output=True, text=True)
        if success:
            self.assertEqual(result.returncode, 0, result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0)
        return result.stdout

    def values(self, sql):
        return self.db.execute(sql).fetchall()

    def finish(self):
        for _ in range(10):
            if self.call('step') == 'done':
                return
        self.fail('bootstrap did not finish')

    def test_resume_and_track_mutations(self):
        self.db.executemany('INSERT INTO EditedMessage(fakeId,text) VALUES (?,?)',
                            [(i, f'original-{i}') for i in range(-2, 300)])
        self.db.execute('INSERT INTO DeletedMessage(fakeId,text) VALUES (1,?)',
                        (b'\x00binary\xff',))
        self.db.commit()
        self.call('install')
        self.assertEqual(self.call('step'), 'more')
        self.assertEqual(self.values('SELECT count(*) FROM MessageMutationJournal'), [(128,)])
        self.assertEqual(self.values('SELECT cursor FROM MessageJournalBootstrapV1 WHERE kind=1'), [(125,)])
        self.call('install')  # An app restart must not reset progress.
        with sqlite3.connect(self.path) as writer:
            writer.execute("UPDATE EditedMessage SET text='updated' WHERE fakeId=1")
            writer.execute('DELETE FROM EditedMessage WHERE fakeId=200')
            writer.execute("INSERT INTO EditedMessage(fakeId,text) VALUES (-10,'behind')")
            writer.execute("INSERT OR REPLACE INTO EditedMessage(fakeId,text) VALUES (201,'replaced')")
            writer.execute("UPDATE EditedMessage SET text='updated-ahead' WHERE fakeId=202")
        self.finish()
        captured = self.values('SELECT kind,fakeId,text FROM MessageMutationJournal')
        self.assertEqual(len(captured), len(set(captured)) + 2)  # New versions ahead of cursor repeat.
        self.assertTrue({(1, i, f'original-{i}') for i in range(-2, 300)} <= set(captured))
        self.assertTrue({(1, 1, 'updated'), (1, -10, 'behind'), (1, 201, 'replaced'),
                         (1, 202, 'updated-ahead'), (2, 1, b'\x00binary\xff')} <= set(captured))
        with self.db:
            self.db.execute("UPDATE EditedMessage SET text='after-done' WHERE fakeId=299")
        self.assertIn((1, 299, 'after-done'), self.values('SELECT kind,fakeId,text FROM MessageMutationJournal'))
        self.assertEqual(self.call('step'), 'done')

    def test_checkpoint_failure_rolls_back_and_retry_copies(self):
        with self.db:
            self.db.execute("INSERT INTO EditedMessage(text) VALUES ('legacy')")
        self.call('install')
        self.db.execute("CREATE TRIGGER fail_progress BEFORE UPDATE ON MessageJournalBootstrapV1"
                        " BEGIN SELECT RAISE(ABORT, 'fail checkpoint'); END")
        self.call('step', success=False)
        self.assertEqual(self.values('SELECT * FROM MessageMutationJournal'), [])
        self.assertEqual(self.values('SELECT cursor,done FROM MessageJournalBootstrapV1 WHERE kind=1'), [(None, 0)])
        self.assertEqual(self.values('SELECT text FROM EditedMessage'), [('legacy',)])
        self.db.execute('DROP TRIGGER fail_progress')
        self.finish()
        self.assertEqual(self.values('SELECT text FROM MessageMutationJournal'), [('legacy',)])

    def test_reinstall_recovers_current_rows_after_missing_trigger(self):
        self.call('install')
        self.finish()
        with self.db:
            self.db.execute('DROP TRIGGER tf_journal_v1_2_ai')
            self.db.execute("INSERT INTO DeletedMessage(text) VALUES ('missed')")
        self.call('install')
        self.finish()
        self.assertEqual(self.values('SELECT kind,text FROM MessageMutationJournal'), [(2, 'missed')])

    def test_projection_matches_schema(self):
        header = (SOURCE / 'tfc/data/tf_journal_bootstrap.h').read_text()
        declaration = header.split('kColumns =', 1)[1].split(';', 1)[0]
        projection = ''.join(re.findall(r'"([^"]+)"', declaration)).split(',')
        self.assertEqual(len(projection), len(set(projection)))
        for table in ('EditedMessage', 'DeletedMessage'):
            self.assertEqual(set(projection), set(columns(table)))


if __name__ == '__main__':
    unittest.main()
