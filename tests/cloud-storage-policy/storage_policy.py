"""Isolated reference policy; not connected to TeleForge or its databases."""
import sqlite3
from dataclasses import dataclass


class Conflict(Exception):
    pass


@dataclass(frozen=True)
class Version:
    revision: int
    operation: str
    payload: bytes


class StoragePolicy:
    def __init__(self, path):
        self.db = sqlite3.connect(path)
        self.db.execute("PRAGMA synchronous=FULL")
        self.db.execute("""CREATE TABLE IF NOT EXISTS records (
            key TEXT PRIMARY KEY, backup_revision INTEGER, backup_operation TEXT,
            backup_payload BLOB, pending_operation TEXT UNIQUE,
            pending_base INTEGER, pending_payload BLOB,
            CHECK ((backup_revision IS NULL AND backup_operation IS NULL AND backup_payload IS NULL)
                OR (backup_revision IS NOT NULL AND backup_operation IS NOT NULL AND backup_payload IS NOT NULL)),
            CHECK ((pending_operation IS NULL AND pending_base IS NULL AND pending_payload IS NULL)
                OR (pending_operation IS NOT NULL AND pending_base IS NOT NULL AND pending_payload IS NOT NULL))
        )""")
        self.db.commit()

    def close(self):
        self.db.close()

    def read(self, key):
        row = self.db.execute("SELECT backup_revision, backup_operation, backup_payload, "
                              "pending_operation, pending_base, pending_payload FROM records WHERE key=?", (key,)).fetchone()
        if row is None:
            return None, None
        backup = Version(*row[:3]) if row[0] is not None else None
        pending = (row[3], row[4], row[5]) if row[3] is not None else None
        return backup, pending

    def stage(self, key, operation, payload):
        if not key or not operation or not isinstance(payload, bytes):
            raise ValueError("key, operation and bytes payload required")
        with self.db:
            self.db.execute("BEGIN IMMEDIATE")
            backup, pending = self.read(key)
            base = backup.revision if backup else 0
            if pending:
                if pending == (operation, base, payload):
                    return
                raise Conflict("pending write must be resolved first")
            try:
                self.db.execute("""INSERT INTO records (key, pending_operation, pending_base, pending_payload)
                    VALUES (?, ?, ?, ?) ON CONFLICT(key) DO UPDATE SET
                    pending_operation=excluded.pending_operation, pending_base=excluded.pending_base,
                    pending_payload=excluded.pending_payload""", (key, operation, base, payload))
            except sqlite3.IntegrityError as error:
                raise Conflict("operation already pending for another key") from error

    def drain_one(self, key, cloud):
        backup, pending = self.read(key)
        if pending is None:
            return False
        operation, base, payload = pending
        # apply must return only after durable commit, including on idempotent retry.
        accepted = cloud.apply(key, operation, base, payload)
        if accepted != Version(base + 1, operation, payload):
            raise Conflict("cloud did not confirm the exact pending version")
        with self.db:
            self.db.execute("BEGIN IMMEDIATE")
            current_backup, current_pending = self.read(key)
            if current_pending != pending or current_backup != backup:
                raise Conflict("local state changed during cloud commit")
            self.db.execute("""UPDATE records SET backup_revision=?, backup_operation=?, backup_payload=?,
                pending_operation=NULL, pending_base=NULL, pending_payload=NULL WHERE key=?""",
                (accepted.revision, accepted.operation, accepted.payload, key))
        return True

    def recover(self, key, cloud):
        # fetch returns the authoritative current version, or None for absence.
        remote = cloud.fetch(key)
        with self.db:
            self.db.execute("BEGIN IMMEDIATE")
            backup, pending = self.read(key)
            if pending:
                if remote == backup or (remote is None and backup is None):
                    return "pending"
                if remote == Version(pending[1] + 1, pending[0], pending[2]):
                    # Re-apply to obtain a durable idempotent commit ACK, not a read ACK.
                    return "retry"
                raise Conflict("remote changed while local write is pending")
            if remote is None:
                if backup is not None:
                    raise Conflict("remote absence cannot erase local backup")
                return "absent"
            if remote.revision < 1 or not remote.operation or not isinstance(remote.payload, bytes):
                raise ValueError("invalid cloud version")
            if backup and (remote.revision < backup.revision or
                    (remote.revision == backup.revision and remote != backup)):
                raise Conflict("cloud version regressed or conflicts with backup")
            self.db.execute("""INSERT INTO records (key, backup_revision, backup_operation, backup_payload)
                VALUES (?, ?, ?, ?) ON CONFLICT(key) DO UPDATE SET backup_revision=excluded.backup_revision,
                backup_operation=excluded.backup_operation, backup_payload=excluded.backup_payload""",
                (key, remote.revision, remote.operation, remote.payload))
            return "recovered"
