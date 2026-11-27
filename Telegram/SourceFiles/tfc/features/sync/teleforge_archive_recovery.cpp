#include "tfc/features/sync/teleforge_archive_recovery.h"

#include "tfc/features/sync/teleforge_archive_connector.h"

#include <stdexcept>
#include <utility>

namespace TeleForge::Cloud {

ArchiveRecovery::ArchiveRecovery(ArchiveConnector &archive, std::uint64_t accountId, int pageSize, Open open)
: ArchiveRecovery([&archive](int limit) { return archive.nextRecoveryPage(limit); },
	accountId, pageSize, std::move(open)) {
}

ArchiveRecovery::ArchiveRecovery(Page page, std::uint64_t accountId, int pageSize, Open open)
: _page(std::move(page))
, _open(std::move(open))
, _accountId(accountId)
, _pageSize(pageSize) {
	if (!_page || !_open || !_accountId || _pageSize < 1 || _pageSize > 8) {
		throw std::invalid_argument("invalid archive recovery configuration");
	}
}

std::optional<RecoveredArchiveEvent> ArchiveRecovery::next() {
	if (_index == _pending.size()) {
		if (_finished) return std::nullopt;
		auto page = _page(_pageSize);
		if (page.size() > std::size_t(_pageSize)) {
			throw std::runtime_error("invalid archive recovery page");
		}
		_finished = page.empty();
		_pending = std::move(page);
		_index = 0;
		if (_finished) return std::nullopt;
	}
	const auto &entry = _pending[_index];
	const auto plain = _open(entry);
	if (!plain) throw std::runtime_error("archive event authentication failed");
	auto event = DecodeArchiveEvent(*plain);
	if (!event) throw std::runtime_error("invalid archive event");
	if (event->accountId != _accountId) throw std::runtime_error("archive account mismatch");
	RecoveredArchiveEvent result{ entry.id, std::move(*event) };
	++_index;
	return result;
}

} // namespace TeleForge::Cloud
