#pragma once

#include "tfc/features/sync/teleforge_archive_recovery.h"

namespace TeleForge::Cloud {

// The tenant must be the exact tenant passed to beginRecovery. The key is
// copied into the returned callback; its owner must manage its lifetime.
// Only schema version 1 (the current ArchiveEvent codec) is supported.
[[nodiscard]] ArchiveRecovery::Open MakeArchiveRecoveryOpen(
	std::string key,
	std::string tenant);

} // namespace TeleForge::Cloud
