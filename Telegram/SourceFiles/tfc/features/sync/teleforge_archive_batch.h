#pragma once

#include "tfc/features/sync/teleforge_archive_event.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace TeleForge::Cloud {

// The source must supply an immutable, strictly increasing sequence per account,
// including across pages and restarts. A database row number is suitable only if
// the source guarantees it is never reused or changed. This type does not create
// that guarantee, persist a cursor, encrypt, enqueue, or acknowledge anything.
struct ArchiveBatchItem {
	std::uint64_t sequence = 0;
	ArchiveEvent event;
};

struct ArchiveBatch {
	// Indices into the supplied page, in source order. Empty means no progress.
	std::vector<std::size_t> indices;
	std::uint64_t lastSequence = 0;
};

// Validates the entire page before returning a bounded prefix. The caller must
// request rows strictly after cursor, in sequence order, from one account.
// A returned cursor is only a proposal: persist it only after every preceding
// item has been durably accepted by a replay-safe destination. In particular,
// the current separate outbox alone is not such a destination across ACKs.
[[nodiscard]] inline std::optional<ArchiveBatch> PlanArchiveBatch(
		std::uint64_t accountId,
		std::uint64_t cursor,
		const std::vector<ArchiveBatchItem> &page,
		std::size_t limit) {
	if (!accountId || !limit) return std::nullopt;
	auto previous = cursor;
	for (const auto &item : page) {
		if (item.sequence <= previous || item.event.accountId != accountId
			|| !EncodeArchiveEvent(item.event)) {
			return std::nullopt;
		}
		previous = item.sequence;
	}
	ArchiveBatch result;
	result.lastSequence = cursor;
	const auto count = (page.size() < limit) ? page.size() : limit;
	result.indices.reserve(count);
	for (auto i = std::size_t(0); i != count; ++i) {
		result.indices.push_back(i);
		result.lastSequence = page[i].sequence;
	}
	return result;
}

} // namespace TeleForge::Cloud
