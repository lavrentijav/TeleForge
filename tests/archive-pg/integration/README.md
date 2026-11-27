# Opt-in real PostgreSQL integration test

This separate test builds the actual `ArchivePg` against libpq, initializes a
new temporary PostgreSQL cluster, runs synthetic-data tests, stops the server,
and removes the cluster and build directory. It never uses a configured server
or application credentials. It requires Python 3, CMake, a C++17 compiler, and a
PostgreSQL installation with server binaries and libpq development files.

```sh
python tests/archive-pg/integration/run.py --run --pg-root "C:/Program Files/PostgreSQL/15"
```

For another installation, supply its root containing `bin`, `include`, and
`lib`. The test requires explicit `--run`; it is not part of the normal test
suite. It uses an ephemeral loopback port, a temporary trust-authenticated
superuser, and no password. Other local processes could connect during the short
run; run only on a trusted machine. The client verifies the server's data
folder before creating tables. If the server cannot be stopped, the script
reports and preserves its temporary directory for manual cleanup. An abrupt
termination (or machine crash) can also leave the server or directory behind.

The test checks repeated schema creation, inserts, an identical retry,
rejection and rollback of a conflicting ciphertext, tenant isolation, and a
repeatable-read paginated snapshot while a second connection commits a new row.
A fresh scan must see both rows. The ciphertext is synthetic and does not test
cryptographic authenticity.
