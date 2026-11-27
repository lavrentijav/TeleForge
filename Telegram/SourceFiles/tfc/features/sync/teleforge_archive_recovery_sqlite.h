#pragma once

#include "tfc/features/sync/teleforge_archive_recovery.h"

#include <filesystem>
#include <string_view>

namespace TeleForge::Cloud {

struct ArchiveStagingResult {
	std::size_t inserted = 0;
	std::size_t duplicates = 0;
};

// directory must be a newly created or existing dedicated staging directory
// under a trusted, access-restricted parent. The historical event_v2 column
// stores authenticated plaintext: full message snapshots for envelope version 1,
// profile/presence records for envelope version 2.
// Each call stages one complete scan atomically; re-scan from the beginning on
// failure. The Page source returns an empty page only at successful EOF.
[[nodiscard]] ArchiveStagingResult StageArchiveRecovery(
	const std::filesystem::path &directory,
	std::uint64_t accountId,
	std::string tenant,
	std::string key,
	int pageSize,
	ArchiveRecovery::Page page);

// Owns the read-only snapshot for the duration of the call. The connector must
// be idle and exclusively available to this call.
[[nodiscard]] ArchiveStagingResult StageArchiveRecovery(
	const std::filesystem::path &directory,
	std::uint64_t accountId,
	std::string tenant,
	std::string key,
	int pageSize,
	ArchiveConnector &archive);

} // namespace TeleForge::Cloud
