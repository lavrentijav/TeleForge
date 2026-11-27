#include "tfc/features/sync/teleforge_cloud_drain.h"

#include "tfc/features/sync/teleforge_archive_connector.h"

#include <stdexcept>
#include <utility>

namespace TeleForge::Cloud {

CloudDrain::CloudDrain(Outbox &outbox, std::string tenant, ArchiveConnector &archive)
: CloudDrain(outbox, std::move(tenant), BatchSink([&archive, schemaReady = false](
		const auto &tenant, const auto &entries) mutable {
	if (!schemaReady) {
		archive.ensureSchema();
		schemaReady = true;
	}
	archive.insertBatch(tenant, entries);
}), BatchTag()) {
}

CloudDrain::CloudDrain(Outbox &outbox, std::string tenant, Sink sink)
: CloudDrain(outbox, std::move(tenant), BatchSink(!sink ? BatchSink() : BatchSink([sink = std::move(sink)](
		const auto &tenant, const auto &entries) {
	for (const auto &entry : entries) {
		sink(tenant, entry);
	}
})), BatchTag()) {
}

CloudDrain::CloudDrain(Outbox &outbox, std::string tenant, BatchSink sink, BatchTag)
: _outbox(outbox)
, _tenant(std::move(tenant))
, _sink(std::move(sink)) {
	if (_tenant.size() != 64 || !_sink) throw std::invalid_argument("invalid cloud drain configuration");
	for (const auto c : _tenant) {
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
			throw std::invalid_argument("invalid cloud drain tenant");
		}
	}
}

int CloudDrain::drain(int limit) {
	if (limit < 1 || limit > kMaxBatch) throw std::invalid_argument("invalid cloud drain limit");
	const auto entries = _outbox.pending(limit);
	if (entries.empty()) return 0;
	_sink(_tenant, entries);
	for (const auto &entry : entries) {
		_outbox.ack(entry.id);
	}
	return int(entries.size());
}

} // namespace TeleForge::Cloud
