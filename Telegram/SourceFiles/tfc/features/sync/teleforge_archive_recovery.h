#pragma once

#include "tfc/features/sync/teleforge_archive_event.h"
#include "tfc/features/sync/teleforge_cloud_outbox.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace TeleForge::Cloud {

class ArchiveConnector;

struct RecoveredArchiveEvent {
	std::string id;
	ArchiveEvent event;
};

// Isolated decoder, not a database applier. Open must authenticate before
// returning plaintext, reject unsupported versions, and use keys for the intended
// account. Use MakeArchiveRecoveryOpen for the authenticated archive envelope;
// injected callbacks must enforce their own metadata binding.
// The source must be an already-started, exclusively owned ArchiveConnector snapshot.
class ArchiveRecovery final {
public:
	using Page = std::function<std::vector<OutboxEntry>(int)>;
	using Open = std::function<std::optional<std::vector<std::uint8_t>>(const OutboxEntry &)>;

	ArchiveRecovery(ArchiveConnector &archive, std::uint64_t accountId, int pageSize, Open open);
	ArchiveRecovery(Page page, std::uint64_t accountId, int pageSize, Open open);

	// Throws on authentication, decoding, account mismatch or source failure.
	// The current row remains pending on open/decode failure. A source failure
	// may invalidate the snapshot; restart a full scan rather than saving a cursor.
	// Returning a row is not a durable acknowledgement of downstream work.
	[[nodiscard]] std::optional<RecoveredArchiveEvent> next();

private:
	Page _page;
	Open _open;
	std::uint64_t _accountId;
	int _pageSize;
	std::vector<OutboxEntry> _pending;
	std::size_t _index = 0;
	bool _finished = false;
};

} // namespace TeleForge::Cloud
