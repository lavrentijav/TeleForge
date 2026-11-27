#include "tfc/features/sync/teleforge_archive_recovery_crypto.h"
#include "tfc/features/sync/teleforge_archive_crypto.h"

#include <stdexcept>
#include <utility>

namespace TeleForge::Cloud {

ArchiveRecovery::Open MakeArchiveRecoveryOpen(std::string key, std::string tenant) {
	if (key.size() != 32 || tenant.empty() || tenant.size() > 1024) {
		throw std::invalid_argument("invalid archive recovery key or tenant");
	}
	return [key = std::move(key), tenant = std::move(tenant)](const OutboxEntry &entry) {
		if (entry.version != 1) return std::optional<std::vector<std::uint8_t>>();
		return ArchiveCrypto::Decrypt(key, tenant, entry.id, std::uint32_t(entry.version), entry.ciphertext);
	};
}

} // namespace TeleForge::Cloud
