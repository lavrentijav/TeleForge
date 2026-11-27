import os
import tempfile
import unittest

from storage_policy import Conflict, StoragePolicy, Version


class Cloud:
    def __init__(self):
        self.records = {}
        self.operations = {}
        self.offline = False
        self.lose_reply = False

    def fetch(self, key):
        if self.offline:
            raise ConnectionError("offline")
        return self.records.get(key)

    def apply(self, key, operation, base, payload):
        if self.offline:
            raise ConnectionError("offline")
        request = (key, base, payload)
        if operation in self.operations:
            if self.operations[operation] != request:
                raise Conflict("operation ID reused")
            return Version(base + 1, operation, payload)
        current = self.records.get(key)
        if (current.revision if current else 0) != base:
            raise Conflict("stale base")
        result = Version(base + 1, operation, payload)
        self.records[key] = result
        self.operations[operation] = request
        if self.lose_reply:
            self.lose_reply = False
            raise ConnectionError("reply lost after commit")
        return result


class PolicyTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.path = os.path.join(self.tmp.name, "local.sqlite")
        self.local = StoragePolicy(self.path)
        self.cloud = Cloud()

    def tearDown(self):
        self.local.close()
        self.tmp.cleanup()

    def reopen(self):
        self.local.close()
        self.local = StoragePolicy(self.path)

    def test_offline_pending_survives_restart_and_ack_retains_backup(self):
        self.local.stage("k", "op1", b"one")
        self.cloud.offline = True
        with self.assertRaises(ConnectionError):
            self.local.drain_one("k", self.cloud)
        self.reopen()
        self.assertEqual(self.local.read("k"), (None, ("op1", 0, b"one")))
        self.cloud.offline = False
        self.assertTrue(self.local.drain_one("k", self.cloud))
        self.reopen()
        self.assertEqual(self.local.read("k"), (Version(1, "op1", b"one"), None))

    def test_lost_ack_retries_and_keeps_old_backup(self):
        self.local.stage("k", "op1", b"one")
        self.local.drain_one("k", self.cloud)
        self.local.stage("k", "op2", b"two")
        self.cloud.lose_reply = True
        with self.assertRaises(ConnectionError):
            self.local.drain_one("k", self.cloud)
        self.reopen()
        self.assertEqual(self.local.read("k"), (Version(1, "op1", b"one"), ("op2", 1, b"two")))
        self.assertEqual(self.local.recover("k", self.cloud), "retry")
        self.local.drain_one("k", self.cloud)
        self.assertEqual(self.local.read("k"), (Version(2, "op2", b"two"), None))

    def test_conflict_never_discards_pending_or_backup(self):
        self.local.stage("k", "op1", b"one")
        self.local.drain_one("k", self.cloud)
        self.local.stage("k", "op2", b"two")
        self.cloud.apply("k", "other", 1, b"other")
        for action in (lambda: self.local.recover("k", self.cloud), lambda: self.local.drain_one("k", self.cloud), lambda: self.local.stage("k", "op3", b"three")):
            with self.assertRaises(Conflict):
                action()
        self.assertEqual(self.local.read("k"), (Version(1, "op1", b"one"), ("op2", 1, b"two")))

    def test_recovery_and_regression(self):
        self.cloud.apply("k", "op1", 0, b"one")
        self.assertEqual(self.local.recover("k", self.cloud), "recovered")
        self.cloud.records["k"] = Version(1, "different", b"bad")
        with self.assertRaises(Conflict):
            self.local.recover("k", self.cloud)
        del self.cloud.records["k"]
        with self.assertRaises(Conflict):
            self.local.recover("k", self.cloud)
        self.assertEqual(self.local.read("k")[0], Version(1, "op1", b"one"))

    def test_bad_ack_and_duplicate_staging(self):
        self.local.stage("k", "op1", b"one")
        self.local.stage("k", "op1", b"one")
        with self.assertRaises(Conflict):
            self.local.stage("other", "op1", b"one")
        class BadCloud:
            def apply(self, *args):
                return Version(1, "wrong", b"one")
        with self.assertRaises(Conflict):
            self.local.drain_one("k", BadCloud())
        self.assertEqual(self.local.read("k"), (None, ("op1", 0, b"one")))


if __name__ == "__main__":
    unittest.main()
