# Archive event codec

This standalone codec is not connected to the application, archive, outbox,
transport, or account lifecycle. Version 1 contains a partial snapshot; version 2
contains all TfMessageBase fields and checks that userId matches the account.
It does not implement database import, deduplication or conflict resolution.
The encoding is plaintext, not encryption,
authentication, an idempotency key, or a remote acknowledgement. Never persist
or transmit it without authenticated encryption and an independently reviewed
key and nonce lifecycle. Account IDs and message contents are sensitive.

Integration is deliberately deferred: the current outbox has its own SQLite
connection and transactions, and ACK deletes by UUID alone. Atomic archive and
outbox writes, account-scoped stable event identity, authenticated durable
remote receipts, retries after ACK, and account/session teardown all need a
coherent design before enabling synchronization. SQLite attached databases do
not generally provide cross-file crash atomicity in WAL mode; independent
commits cannot close the dual-write gap. Existing data is not migrated.

Run independently: `cmake -S tests/archive-event -B <build-dir>`, then
`cmake --build <build-dir>` and `ctest --test-dir <build-dir> --output-on-failure`.
