# Cloud outbox foundation

This is an isolated building block, not replication or a synchronization feature.
It is not connected to the application, archive, transport, or account lifecycle.

The caller MUST encrypt and authenticate the complete sensitive payload before
calling `enqueue`. The outbox stores the supplied bytes unchanged; it cannot
verify that they are encrypted. Never put profile data, plaintext, keys, or
sensitive metadata in the database path, UUID, version, or payload. Ciphertext
length, version, insertion order, UUIDs and pending status remain visible. Key
management, nonce uniqueness, authenticated encryption and access control are
caller's responsibilities. Do not use this API if these requirements cannot be
met. SQLite journal files and backups can retain ciphertext after ACK.

Use a separate dedicated new path per account with Create; the API does not
identify or enforce accounts, so callers must prevent cross-account path reuse.
Open accepts only this component's application ID and supported schema versions. Never point either at archive data. An
interrupted Create may leave a file that Open rejects; inspect it manually, do
not remove it automatically. Each instance must be confined to one thread.
SQLite locking coordinates separate instances/processes. Errors throw; do not
interpret an error as successful enqueue or ACK.

Generate an ID once per operation and retain it with the encrypted bytes until
successful enqueue and across retries. Retrying identical ID/version/bytes while
pending is safe; a different value with the same ID is rejected. Reading does
not claim or remove entries, so retries and multiple readers can deliver
duplicates. ACK only after durable remote acceptance; receiver-side deduplication
by UUID is mandatory. ACK is idempotent and retains an ID tombstone; any later
enqueue with that ID fails, even with identical bytes. ACK of an unknown ID is a
no-op, not a reservation. Tombstones grow without bound and reveal historical
IDs; payload bytes may remain in SQLite files. Schema 1 databases upgrade
atomically, but IDs deleted by earlier ACKs cannot be recovered. Older binaries
must not access upgraded databases. No atomicity with the archive or remote
system is provided; callers must solve the dual-write gap before integrating.
Version identifies the caller's opaque encrypted envelope format, not a database
migration.

Use a local filesystem with reliable SQLite locking and flush semantics; durable
commit cannot compensate for faulty hardware/filesystems. Protect the directory
and ensure only trusted code can modify the database. The outbox does not
provide tamper detection, secure deletion, retention, scheduling, or conflict
resolution.
