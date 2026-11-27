#pragma once

#include "tfc/features/sync/teleforge_archive_connector.h"

#include <string>
#include <vector>

struct sqlite3;

namespace TeleForge::Cloud {

// Local SQLite archive destination (WAL, synchronous FULL). Owns one connection
// to the file at the given path, creating it if missing. Synchronous and
// thread-confined. The caller supplies authenticated ciphertext; tenant IDs are
// opaque lowercase 64-character hex strings and IDs are UUIDv4 strings from
// Outbox::NewId().
class ArchiveSqlite final : public ArchiveConnector {
public:
	explicit ArchiveSqlite(std::string path);
	ArchiveSqlite(const ArchiveSqlite &) = delete;
	ArchiveSqlite &operator=(const ArchiveSqlite &) = delete;
	~ArchiveSqlite() override;

	// The schema is created on open; this is an idempotent re-check.
	void ensureSchema() override;
	// Returns only after commit; a conflicting ID throws, never overwrites.
	void insert(const std::string &tenant, const OutboxEntry &entry) override;
	// One transaction for the whole page: all entries commit or none do.
	void insertBatch(const std::string &tenant, const std::vector<OutboxEntry> &entries) override;

	// One read transaction is the stable snapshot; later commits (even from
	// other connections) are not visible until a new scan.
	void beginRecovery(const std::string &tenant) override;
	std::vector<OutboxEntry> nextRecoveryPage(int limit) override;
	void endRecovery() override;
	void cancelRecovery() noexcept override;

private:
	sqlite3 *_db = nullptr;
	bool _recovering = false;
	bool _finished = false;
	std::string _tenant;
	std::string _after;
};

} // namespace TeleForge::Cloud
