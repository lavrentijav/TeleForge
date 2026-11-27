#pragma once

#include "tfc/features/sync/teleforge_archive_event.h"
#include "tfc/features/sync/teleforge_cloud_outbox.h"

#include <cstdint>
#include <string>
#include <string_view>

struct sqlite3;

namespace TeleForge::Cloud {

class CloudDrain;

// Keep the staging DB and destination outboxes with the source journal. Calls
// for a tenant must be serialized across workers and processes.
class JournalCloudBridge final {
public:
	static JournalCloudBridge Create(const std::string &path);
	static JournalCloudBridge Open(const std::string &path);
	JournalCloudBridge(JournalCloudBridge &&other) noexcept;
	JournalCloudBridge(const JournalCloudBridge &) = delete;
	JournalCloudBridge &operator=(const JournalCloudBridge &) = delete;
	~JournalCloudBridge();

	// eventId is the journal's UUID, not fakeId. key must be the explicit
	// 32-byte account key; tenant must be the same one used by CloudDrain.
	// Identical retries reuse the persisted envelope. A mismatch fails closed.
	void enqueue(Outbox &outbox, std::string_view key, const std::string &tenant,
		std::uint64_t accountId, const std::string &eventId, const ArchiveEvent &event);

	// Read-only source, one pending row per destination. Commits progress
	// before handing the entry to a drain; returns the number acknowledged.
	int uploadBatch(const std::string &journalPath, Outbox &outbox, CloudDrain &drain,
		std::string_view key, const std::string &tenant, std::uint64_t accountId,
		const std::string &destination, int limit);
private:
	explicit JournalCloudBridge(sqlite3 *db);
	sqlite3 *_db = nullptr;
};

} // namespace TeleForge::Cloud
