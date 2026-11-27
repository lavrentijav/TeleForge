import pathlib
import re
import sqlite3
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SCHEMA = ROOT / 'Telegram/SourceFiles/tfc/features/teleforge/teleforge_unified_db.h'


def columns(name):
    source = SCHEMA.read_text(encoding='utf-8')
    block = source.split('make_table<' + name + '>(', 1)[1].split('\n\t\tmake_table<', 1)[0]
    return re.findall(r'make_column\("([^"]+)"', block)


class JournalSchemaTest(unittest.TestCase):
    def test_columns_match_both_source_tables(self):
        journal = set(columns('MessageMutationJournal')) - {'id', 'eventId', 'kind'}
        self.assertEqual(journal, set(columns('EditedMessage')))
        self.assertEqual(journal, set(columns('DeletedMessage')))
        self.assertNotIn('postAuthor', journal)
        self.assertNotIn('replyMarkupSerialized', journal)

    def test_additive_table_and_transaction_semantics(self):
        # This exercises SQLite's guarantees, not the C++ capture path or ORM migration.
        db = sqlite3.connect(':memory:')
        db.execute('CREATE TABLE EditedMessage (fakeId INTEGER PRIMARY KEY, userId INTEGER, text TEXT)')
        db.execute("INSERT INTO EditedMessage VALUES (1, 42, 'old')")
        db.commit()
        db.execute('CREATE TABLE MessageMutationJournal (eventId TEXT PRIMARY KEY, kind INTEGER, fakeId INTEGER, userId INTEGER, text TEXT)')
        self.assertEqual(db.execute('SELECT * FROM EditedMessage').fetchall(), [(1, 42, 'old')])
        db.execute("CREATE TRIGGER fail_journal BEFORE INSERT ON MessageMutationJournal BEGIN SELECT RAISE(ABORT, 'injected failure'); END")
        with self.assertRaises(sqlite3.IntegrityError):
            with db:
                db.execute("INSERT INTO EditedMessage VALUES (2, 42, 'new')")
                db.execute("INSERT INTO MessageMutationJournal VALUES ('event-1', 1, 2, 42, 'new')")
        self.assertEqual(db.execute('SELECT COUNT(*) FROM EditedMessage').fetchone()[0], 1)
        self.assertEqual(db.execute('SELECT COUNT(*) FROM MessageMutationJournal').fetchone()[0], 0)
        db.execute('DROP TRIGGER fail_journal')
        db.execute('BEGIN')
        db.execute("INSERT INTO EditedMessage VALUES (2, 42, 'new')")
        db.execute("INSERT INTO MessageMutationJournal VALUES ('event-1', 1, 2, 42, 'new')")
        db.commit()
        db.execute("UPDATE EditedMessage SET text = 'changed' WHERE fakeId = 2")
        self.assertEqual(db.execute('SELECT eventId, userId, text FROM MessageMutationJournal').fetchone(), ('event-1', 42, 'new'))


if __name__ == '__main__':
    unittest.main()
