#pragma once

#include "tfc/features/sync/teleforge_cloud_outbox.h"

#include <functional>
#include <string>

namespace TeleForge::Cloud {

class ArchiveConnector;

// Synchronous, caller-driven and thread-confined. Neither dependency is owned.
// The sink must return only after durable acceptance of the exact tenant,
// ID, version and ciphertext, and must reject conflicting IDs.
class CloudDrain final {
public:
	using Sink = std::function<void(const std::string &, const OutboxEntry &)>;
	using BatchSink = std::function<void(const std::string &, const std::vector<OutboxEntry> &)>;
	static constexpr int kMaxBatch = 8;

	CloudDrain(Outbox &outbox, std::string tenant, ArchiveConnector &archive);
	CloudDrain(Outbox &outbox, std::string tenant, Sink sink);
	// Hands at most limit pending entries, in order, to the destination as one
	// batch, then acknowledges them one by one. A failed batch acknowledges
	// nothing (a per-entry sink may still have accepted a prefix remotely);
	// a failed local acknowledgement leaves the rest pending. Retry the same
	// outbox: the destination must treat exact repeats as success.
	int drain(int limit);

private:
	struct BatchTag {};
	CloudDrain(Outbox &outbox, std::string tenant, BatchSink sink, BatchTag);

	Outbox &_outbox;
	std::string _tenant;
	BatchSink _sink;
};

} // namespace TeleForge::Cloud
