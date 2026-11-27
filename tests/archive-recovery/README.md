# Authenticated archive staging

In **TeleForge → Synchronization**, select PostgreSQL and save the connection.
With the archive key saved for the signed-in account, choose **Recover PostgreSQL
archive to staging** and confirm. Recovery uses the saved connection (including
its configured SSH tunnel) rather than unsaved form fields, and has no sync-key
fallback. Each successful run reports its own `archive-staging.sqlite3` path
under `tdata/teleforge-archive-recovery-*/staging/`. Protect that plaintext file
and keep the profile directory access-restricted. There is no promotion or
merge into the live database.

`StageArchiveRecovery` takes an explicit account ID, tenant, and raw 32-byte AES
key. The PostgreSQL overload takes an already-open, idle, exclusive connection
and owns one read-only repeatable-read scan. The page overload expects a complete
scan of the supplied tenant; an empty page means successful EOF. Neither opens a
client connection or applies changes to a live database.

Pass a dedicated directory under a trusted, access-restricted parent. On the
first call the directory must not exist. On subsequent calls its fixed file,
`archive-staging.sqlite3`, must have the staging schema. Do not use an untrusted
or concurrently modified directory. The file and its SQLite journals may contain
sensitive **plaintext**. The caller controls filesystem permissions and cleanup.

Every row must pass AES-256-GCM authentication against tenant, event ID and
archive row version (currently 1). The authenticated payload must decode as a
complete v2 event, including a matching event and snapshot account. The table
`recovered_archive_events` holds the exact validated v2 bytes in `event_v2`, along
with the immutable encrypted row. Its primary key is `(tenant, event_id)`. Exact
replays are counted as duplicates; a different ciphertext for the same identity
is a conflict even if it decrypts to the same payload.

A full scan commits once. Authentication, decoding, identity, source, or SQLite
failure rolls back the scan; a first failure may leave an empty staging schema.
Restart from the beginning, not from a saved cursor. An empty scan cannot verify
a key or account because it has no events to authenticate. Staging does not
rebuild message history, download media, or promote data back into the client.
The older standalone `ArchiveRecovery::next()` decoder is not a staging API.

Run: `cmake -S tests/archive-recovery -B <build-dir>`, `cmake --build
<build-dir> --config Debug`, then `ctest --test-dir <build-dir> -C Debug
--output-on-failure`. The standalone tests exercise the staging writer with real
AES-GCM and bundled SQLite via the page source, not against a PostgreSQL server.
