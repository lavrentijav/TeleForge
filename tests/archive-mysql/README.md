# ArchiveMysql test

Two executables are built from `main.cpp`:

- `archive_mysql_stub_test` (always): compiles the not-compiled branch (no
  `TELEFORGE_WITH_MYSQL`) and checks the constructor throws
  `std::runtime_error("MySQL support not compiled")`. No database involved.
- `archive_mysql_test` (only when CMake finds `mysql.h` and a client library via
  `find_path(MYSQL_INCLUDE_DIR ...)` / `find_library(MYSQL_LIBRARY ...)`): the
  real `ArchiveMysql` against a live MySQL/MariaDB server.

The real test prints `SKIPPED` and exits 0 unless `TF_TEST_MYSQL_URL` is set:

```sh
TF_TEST_MYSQL_URL="host=127.0.0.1 port=3306 user=root password=... dbname=test" \
    ctest --test-dir <build> -C Debug --output-on-failure
```

It creates `teleforge_archive_events_v1` if absent (never drops it), uses random
tenants, and deletes only those tenants' rows at the end. Use a throwaway or
dedicated database anyway. Cases: validation, exact retry, conflicting
ciphertext/version, tenant isolation, binary and ~1 MiB payloads, batch
rollback (conflict in the middle, invalid entry, empty batch), recovery paging
for every limit 1..8, snapshot isolation against a second connection, state
guards during recovery, and cancel safety (never begun, twice, after end,
destructor). The test does not need a server with a large `max_allowed_packet`.

```sh
cmake -S tests/archive-mysql -B <build> -G "Visual Studio 17 2022" -A x64
cmake --build <build> --config Debug
ctest --test-dir <build> -C Debug
```
