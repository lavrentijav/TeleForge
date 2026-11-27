# Cloud drain

`CloudDrain` is a synchronous, caller-driven building block, not a running
sync client. It opens no connections, starts no threads, and performs no UI,
transport, scheduling, backoff, account lifecycle or schema initialization.
The caller owns the outbox, archive and idle, exclusive PostgreSQL connection,
chooses the opaque tenant and must keep them alive for the entire drain.
Use a distinct dedicated outbox path and appropriate tenant per account; this
component cannot verify their association or provide database authorization.

Only already authenticated, encrypted envelopes may be enqueued. Neither this
service nor the outbox can detect plaintext; keys, nonce uniqueness, encryption,
authentication, transport security and access control remain the caller's
responsibility. IDs, ciphertext sizes, versions and ordering remain observable.
See `../cloud-outbox/README.md` for storage and tombstone limitations.

Each entry is committed separately by `ArchivePg::insert` and then ACKed by
its exact local ID. An error stops the batch; earlier ACKs remain committed.
A lost commit response, crash, or failed local ACK can cause redelivery: the
archive must retain and compare the exact version and ciphertext for a tenant
and ID. A conflicting ID fails closed and blocks later entries until resolved.
The injectable sink is trusted to honor the same durable commit and conflict
contract; a lying server or untrusted database writer defeats this guarantee.
An ACK is not atomic with the remote commit or the caller's original local
mutation, and there is no end-to-end exactly-once or dual-write guarantee.

The limit is 1–8 entries per call, not a byte limit. `Outbox::pending` loads the
whole batch into memory and accepts entries larger than ArchivePg's ~16 MiB
limit, which will block progress. Enforce compatible payload limits before
enqueue. Keep outbox files on a reliable local filesystem, protect them from
untrusted writes, and coordinate callers; reads do not claim entries. Concurrent
drainers can send duplicates and must not use different tenants for one outbox.
No production integration, live PostgreSQL failure testing, or real process-kill
crash testing is provided by this isolated service test.
