#pragma once

#include "tfc/features/sync/teleforge_archive_connector.h"
#include "tfc/features/sync/teleforge_profile_archive.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace TeleForge::Archive {

// Everything one account's archive needs. Paths of the staging DB and outbox
// are derived from journalPath + tenant + destination, so one journal can feed
// several destinations without them sharing progress.
struct Config {
	std::string journalPath;   // The local database that holds MessageMutationJournal.
	std::string tenant;        // Opaque 64-char lowercase hex tenant (e.g. PgTenantId).
	std::uint64_t accountId = 0;
	std::string key;           // Exactly 32 bytes; anything else disables sending.
	std::string destination;   // Stable name of the cloud destination (progress key).
};

struct UploadResult {
	bool ok = false;
	bool more = false;   // The page was full; call upload again.
	int sent = 0;        // Journal rows durably accepted by the destination.
	std::string error;   // Non-empty when !ok. Pending rows stay queued for the next call.
};

// The archive module: the local journal is the durable record, the cloud is the
// primary destination. upload() moves journal rows to the destination through
// whichever ArchiveConnector the factory returns, batching and retrying inside
// the connector contract. It never throws: an unreachable destination, a bad
// key or a conflicting row is reported in the result and the data stays queued.
// Calls for one tenant must be serialized across threads and processes.
class Module final {
public:
	// Called once per upload(); may throw when the destination is unreachable.
	using ConnectorFactory = std::function<std::unique_ptr<Cloud::ArchiveConnector>()>;

	Module(Config config, ConnectorFactory factory);

	// Seals a profile / exact-presence observation and queues it durably in the
	// local events outbox (the next upload() delivers it). Returns false, and
	// queues nothing, when the key is unusable or the event is invalid or belongs
	// to another account. Safe while the cloud is unreachable.
	[[nodiscard]] bool enqueue(const Cloud::ProfileArchiveEvent &event) noexcept;

	// Delivers the journal rows and then the queued observations, at most limit
	// of each per call.
	[[nodiscard]] UploadResult upload(int limit) noexcept;

private:
	Config _config;
	ConnectorFactory _factory;
};

} // namespace TeleForge::Archive
