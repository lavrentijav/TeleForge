#pragma once

#include "tfc/features/sync/teleforge_cloud_outbox.h"

namespace TeleForge::Cloud {

// Synchronous, thread-confined access to one archive destination. Tenant IDs
// scope operations, but do not replace backend authorization.
class ArchiveConnector {
public:
	virtual ~ArchiveConnector() = default;

	virtual void ensureSchema() = 0;
	// Return only after durable acceptance. Exact retries succeed; the same
	// tenant + ID with different version or ciphertext must fail.
	virtual void insert(const std::string &tenant, const OutboxEntry &entry) = 0;
	// Same contract for a page of entries. Connectors that can should override
	// this to commit the whole page in one transaction (all or nothing); the
	// default is only a per-entry loop, so a failure may leave earlier entries
	// accepted. Exact retries of accepted entries must still succeed.
	virtual void insertBatch(const std::string &tenant, const std::vector<OutboxEntry> &entries) {
		for (const auto &entry : entries) {
			insert(tenant, entry);
		}
	}

	// One stable snapshot, exclusively held until end or cancel. Pages are
	// ordered by ID; empty means EOF. Restart a new scan after failure, never
	// persist a cursor. A failed begin must not leave a snapshot active.
	virtual void beginRecovery(const std::string &tenant) = 0;
	virtual std::vector<OutboxEntry> nextRecoveryPage(int limit) = 0;
	virtual void endRecovery() = 0;
	// Best-effort rollback; safe even if a failed read or end already closed it.
	virtual void cancelRecovery() noexcept = 0;
};

} // namespace TeleForge::Cloud
