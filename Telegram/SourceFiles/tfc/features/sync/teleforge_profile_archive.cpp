#include "tfc/features/sync/teleforge_profile_archive.h"
#include "tfc/features/sync/teleforge_archive_crypto.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace TeleForge::Cloud {
namespace {

using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t kMaxField = 4096;
constexpr int kPageSize = 8; // ArchivePg recovery page limit.
const Bytes kMagic = { 'T', 'F', 'P', '1' };
enum Tag : std::uint8_t { Profile = 1, Online, Offline, Fact };

bool ValidFactKind(std::uint64_t kind) {
	return kind >= 1 && kind <= std::uint64_t(FactKind::LastKind);
}

void Put(Bytes &bytes, std::uint64_t value, int width) {
	while (width > 0) bytes.push_back(std::uint8_t(value >> (8 * --width)));
}

struct Reader {
	const Bytes &bytes;
	std::size_t offset = kMagic.size();
	bool valid = true;

	std::uint64_t get(std::size_t width) {
		if (!valid || width > bytes.size() - offset) {
			valid = false;
			return 0;
		}
		std::uint64_t result = 0;
		while (width--) result = (result << 8) | bytes[offset++];
		return result;
	}

	std::string field() {
		const auto size = get(2);
		if (!valid || size > kMaxField || size > bytes.size() - offset) {
			valid = false;
			return {};
		}
		const auto start = offset;
		offset += std::size_t(size);
		return std::string(bytes.begin() + start, bytes.begin() + offset);
	}
};

std::optional<ProfileArchiveEvent> Decode(const Bytes &bytes) {
	if (bytes.size() < kMagic.size()
		|| !std::equal(kMagic.begin(), kMagic.end(), bytes.begin())) {
		return std::nullopt;
	}
	Reader reader{ bytes };
	const auto tag = reader.get(1);
	ProfileArchiveEvent event;
	event.accountId = reader.get(8);
	event.userId = reader.get(8);
	event.observedAt = reader.get(8);
	switch (tag) {
	case Profile:
		event.value = ProfileSnapshot{ reader.field(), reader.field(), reader.field() };
		break;
	case Online:
		event.value = ExactPresence{ ExactOnline{} };
		break;
	case Offline: {
		const auto wasOnline = reader.get(8);
		if (!wasOnline) return std::nullopt;
		event.value = ExactPresence{ ExactOffline{ wasOnline } };
		break;
	}
	case Fact: {
		ArchiveFact fact;
		const auto kind = reader.get(1);
		if (!ValidFactKind(kind)) return std::nullopt;
		fact.kind = FactKind(kind);
		fact.peerId = reader.get(8);
		fact.refId = reader.get(8);
		fact.value = reader.field();
		event.value = std::move(fact);
		break;
	}
	default: return std::nullopt;
	}
	if (!reader.valid || reader.offset != bytes.size() || !event.accountId
		|| !event.userId || !event.observedAt) {
		return std::nullopt;
	}
	return event;
}

} // namespace

std::optional<OutboxEntry> SealProfileArchiveEvent(
		std::string_view key,
		std::string_view tenant,
		std::string id,
		const ProfileArchiveEvent &event) {
	if (!event.accountId || !event.userId || !event.observedAt) return std::nullopt;
	const auto profile = std::get_if<ProfileSnapshot>(&event.value);
	const auto fact = std::get_if<ArchiveFact>(&event.value);
	const auto presence = std::get_if<ExactPresence>(&event.value);
	const auto offline = presence ? std::get_if<ExactOffline>(presence) : nullptr;
	if (fact && (!ValidFactKind(std::uint64_t(fact->kind)) || fact->value.size() > kMaxField)) {
		return std::nullopt;
	}
	Bytes bytes = kMagic;
	bytes.push_back(profile ? Profile : fact ? Fact : offline ? Offline : Online);
	Put(bytes, event.accountId, 8);
	Put(bytes, event.userId, 8);
	Put(bytes, event.observedAt, 8);
	if (profile) {
		for (const auto field : { &profile->firstName, &profile->lastName, &profile->username }) {
			if (field->size() > kMaxField) return std::nullopt;
			Put(bytes, field->size(), 2);
			bytes.insert(bytes.end(), field->begin(), field->end());
		}
	} else if (fact) {
		Put(bytes, std::uint64_t(fact->kind), 1);
		Put(bytes, fact->peerId, 8);
		Put(bytes, fact->refId, 8);
		Put(bytes, fact->value.size(), 2);
		bytes.insert(bytes.end(), fact->value.begin(), fact->value.end());
	} else if (offline) {
		if (!offline->wasOnline) return std::nullopt;
		Put(bytes, offline->wasOnline, 8);
	}
	auto ciphertext = ArchiveCrypto::Encrypt(key, tenant, id, kProfileArchiveVersion, bytes);
	if (!ciphertext) return std::nullopt;
	return OutboxEntry{ std::move(id), kProfileArchiveVersion, std::move(*ciphertext) };
}

std::optional<OpenedProfileArchiveEvent> OpenProfileArchiveEvent(
		std::string_view key,
		std::string_view tenant,
		std::uint64_t accountId,
		const OutboxEntry &row) {
	if (row.version != kProfileArchiveVersion) return std::nullopt;
	auto bytes = ArchiveCrypto::Decrypt(key, tenant, row.id, row.version, row.ciphertext);
	auto event = bytes ? Decode(*bytes) : std::nullopt;
	if (!event || event->accountId != accountId) return std::nullopt;
	return OpenedProfileArchiveEvent{ std::move(*event), std::move(*bytes) };
}

ProfileArchiveView ReadProfileArchive(
		ArchiveConnector &connector,
		const std::string &tenant,
		std::string_view key,
		std::uint64_t accountId,
		std::uint64_t userId) {
	if (!accountId || !userId || key.size() != 32 || tenant.empty() || tenant.size() > 1024) {
		throw std::invalid_argument("invalid profile archive scope or key");
	}
	ProfileArchiveView view;
	std::string previousId;
	// Rows are strictly increasing by ID, so equal times prefer the later row.
	const auto consider = [](auto &target, const auto &event) {
		if (!target || target->observedAt <= event.observedAt) target = event;
	};
	std::vector<std::pair<std::string, ProfileArchiveEvent>> facts;
	connector.beginRecovery(tenant);
	try {
		for (;;) {
			const auto page = connector.nextRecoveryPage(kPageSize);
			if (page.empty()) break;
			for (const auto &row : page) {
				if (row.id <= previousId) throw std::runtime_error("unordered profile archive page");
				previousId = row.id;
				if (row.version != kProfileArchiveVersion) continue;
				const auto opened = OpenProfileArchiveEvent(key, tenant, accountId, row);
				if (!opened) {
					throw std::runtime_error("invalid profile archive row or account scope");
				}
				const auto &event = opened->event;
				if (event.userId != userId) continue;
				if (const auto presence = std::get_if<ExactPresence>(&event.value)) {
					consider(view.presence, event);
					if (std::holds_alternative<ExactOffline>(*presence)) {
						consider(view.lastExactOffline, event);
					}
				} else if (std::holds_alternative<ArchiveFact>(event.value)) {
					facts.emplace_back(row.id, event);
				} else {
					consider(view.profile, event);
				}
			}
		}
		connector.endRecovery();
	} catch (...) {
		connector.cancelRecovery();
		throw;
	}
	std::stable_sort(facts.begin(), facts.end(), [](const auto &a, const auto &b) {
		return a.second.observedAt != b.second.observedAt
			? a.second.observedAt < b.second.observedAt
			: a.first < b.first;
	});
	view.facts.reserve(facts.size());
	for (auto &entry : facts) view.facts.push_back(std::move(entry.second));
	return view;
}

} // namespace TeleForge::Cloud
