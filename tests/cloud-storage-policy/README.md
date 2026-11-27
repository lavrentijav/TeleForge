# Cloud-authoritative storage policy reference

This standalone Python/SQLite prototype is **not integrated into TeleForge** and
must not be pointed at existing user databases. It describes a testable policy,
not a production storage engine. Run `python -m unittest -v test_storage_policy`
from this directory.

Cloud is authoritative; SQLite retains the last confirmed cloud version as a
local backup and also durably stages at most one unconfirmed write per key.
Staging commits before any network call. Offline errors, ambiguous outcomes,
failed ACKs and conflicts leave both backup and pending data intact. A write is
confirmed locally only after the cloud adapter returns the exact committed
version. A lost reply is retried using the same operation ID and bytes. Recovery
reads cloud state, but a read alone never ACKs a pending write. No eviction or
physical deletion API is provided. Represent deletion as an authenticated
payload/tombstone if required; application-level deletion is not implemented.

The trusted cloud adapter must implement `fetch(key)` and
`apply(key, operation, base, payload)`. `apply` must atomically compare the
current per-key revision with `base` (0 means absent), commit revision `base+1`,
and return the exact `Version` only after durable commit. It must permanently
deduplicate globally unique operation IDs by the full key/base/payload request,
return the original result on retries even after later writes, and reject ID
reuse or a stale base. Fetch must return an authoritative committed version or
None, not a stale replica. Conflict resolution is deliberately manual; do not
silently overwrite either side. An external writer must obey the same contract.
A trusted adapter and properly durable SQLite filesystem are essential.

Existing `CloudDrain`/`ArchivePg` provide useful idempotent immutable-envelope
insertion, but do not supply this per-key compare-and-swap contract or an atomic
backup-and-pending local transaction. Reusing their ACK directly would delete
the pending payload without preserving this policy's backup. Consequently this
prototype does not call them or change their behavior.

Limitations: single pending operation per key; no automatic merge, enumeration,
background scheduling, encryption, identity/authentication, account isolation,
SQL schema migration, corruption recovery, secure deletion, key management,
or cloud implementation. The caller must supply unique opaque IDs, encrypted and
authenticated payloads, access control and a dedicated protected database per
account. Metadata remains visible. No multi-process synchronization protocol,
real PostgreSQL, power-loss, filesystem fault, or production integration tests
are provided. A restored or rolled-back SQLite file may be stale; always recover
against authoritative cloud before staging writes after restore. Local disk loss
before cloud commit loses pending writes; SQLite is not an independent backup of
itself. Retaining the latest backup is not version history or disaster recovery.
