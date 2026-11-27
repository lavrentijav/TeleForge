#include "tfc/features/sync/teleforge_profile_archive.h"

#include <stdexcept>

using namespace TeleForge::Cloud;

namespace {

void Check(bool condition) {
	if (!condition) throw std::logic_error("profile archive assertion failed");
}

struct Connector final : ArchiveConnector {
	std::vector<OutboxEntry> rows;
	std::size_t index = 0;
	bool active = false;
	bool failEnd = false;
	int cancelled = 0;

	void ensureSchema() override {}
	void insert(const std::string &, const OutboxEntry &entry) override {
		rows.push_back(entry);
	}
	void beginRecovery(const std::string &tenant) override {
		Check(!active && tenant == "tenant");
		index = 0;
		active = true;
	}
	std::vector<OutboxEntry> nextRecoveryPage(int limit) override {
		Check(active && limit > 0);
		if (index == rows.size()) return {};
		return { rows[index++] };
	}
	void endRecovery() override {
		Check(active);
		if (failEnd) throw std::runtime_error("end failed");
		active = false;
	}
	void cancelRecovery() noexcept override {
		++cancelled;
		active = false;
	}
};

} // namespace

int main() {
	const auto key = std::string(32, 'k');
	Connector source;
	const auto add = [&](const char *id, const ProfileArchiveEvent &event) {
		const auto row = SealProfileArchiveEvent(key, "tenant", id, event);
		Check(bool(row));
		source.insert("tenant", *row);
	};
	source.insert("tenant", { "00", 1, { 0 } });
	add("01", { 42, 7, 200, ProfileSnapshot{ "Old", "", "" } });
	add("02", { 42, 7, 100, ExactPresence{ ExactOffline{ 91 } } });
	add("03", { 42, 7, 200, ProfileSnapshot{ "New", "", "alias" } });
	add("04", { 42, 7, 99, ExactPresence{ ExactOffline{ 98 } } });
	add("05", { 42, 7, 201, ExactPresence{ ExactOnline{} } });
	add("06", { 42, 8, 300, ExactPresence{ ExactOffline{ 250 } } });
	const auto view = ReadProfileArchive(source, "tenant", key, 42, 7);
	Check(!source.active && source.cancelled == 0);
	Check(view.profile && std::get<ProfileSnapshot>(view.profile->value).firstName == "New");
	Check(view.presence && view.presence->observedAt == 201
		&& std::holds_alternative<ExactOnline>(std::get<ExactPresence>(view.presence->value)));
	Check(view.lastExactOffline && view.lastExactOffline->observedAt == 100
		&& std::get<ExactOffline>(std::get<ExactPresence>(view.lastExactOffline->value)).wasOnline == 91);
	const auto missing = ReadProfileArchive(source, "tenant", key, 42, 9);
	Check(!missing.profile && !missing.presence && !missing.lastExactOffline);
	Check(!SealProfileArchiveEvent(key, "tenant", "07", { 42, 7, 1, ExactPresence{ ExactOffline{} } }));
	Check(!SealProfileArchiveEvent(key, "tenant", "07", { 0, 7, 1, ProfileSnapshot{} }));

	// Facts: any other thing Telegram told us about a user (photo, bio, phone, membership...).
	{
		Connector facts;
		const auto put = [&](const char *id, const ProfileArchiveEvent &event) {
			const auto row = SealProfileArchiveEvent(key, "tenant", id, event);
			Check(bool(row));
			facts.insert("tenant", *row);
		};
		put("10", { 42, 7, 500, ArchiveFact{ FactKind::About, 0, 0, "second bio" } });
		put("11", { 42, 7, 400, ArchiveFact{ FactKind::About, 0, 0, "first bio" } });
		put("12", { 42, 7, 450, ArchiveFact{ FactKind::Joined, 1000, 0, "" } });
		put("13", { 42, 8, 460, ArchiveFact{ FactKind::PhotoChanged, 0, 99, "" } });
		put("14", { 42, 7, 470, ProfileSnapshot{ "Name", "", "nick" } });
		const auto view = ReadProfileArchive(facts, "tenant", key, 42, 7);
		Check(view.facts.size() == 3);
		Check(view.facts[0].observedAt == 400 && view.facts[1].observedAt == 450 && view.facts[2].observedAt == 500);
		Check(std::get<ArchiveFact>(view.facts[0].value).value == "first bio");
		Check(std::get<ArchiveFact>(view.facts[1].value).kind == FactKind::Joined
			&& std::get<ArchiveFact>(view.facts[1].value).peerId == 1000);
		Check(view.profile && std::get<ProfileSnapshot>(view.profile->value).username == "nick");
		Check(!view.presence && !view.lastExactOffline);
		const auto other = ReadProfileArchive(facts, "tenant", key, 42, 8);
		Check(other.facts.size() == 1 && std::get<ArchiveFact>(other.facts[0].value).refId == 99);
		// Round trip through open keeps every field.
		const auto sealed = SealProfileArchiveEvent(key, "tenant", "20",
			{ 42, 7, 600, ArchiveFact{ FactKind::Reaction, 5, 77, "ð" } });
		Check(bool(sealed));
		const auto opened = OpenProfileArchiveEvent(key, "tenant", 42, *sealed);
		Check(bool(opened));
		const auto &fact = std::get<ArchiveFact>(opened->event.value);
		Check(fact.kind == FactKind::Reaction && fact.peerId == 5 && fact.refId == 77 && fact.value == "ð");
		// Invalid facts are never sealed.
		Check(!SealProfileArchiveEvent(key, "tenant", "21", { 42, 7, 1, ArchiveFact{ FactKind(0), 0, 0, "" } }));
		Check(!SealProfileArchiveEvent(key, "tenant", "22", { 42, 7, 1, ArchiveFact{ FactKind(200), 0, 0, "" } }));
		Check(!SealProfileArchiveEvent(key, "tenant", "23", { 42, 7, 1,
			ArchiveFact{ FactKind::About, 0, 0, std::string(4097, 'x') } }));
		Check(SealProfileArchiveEvent(key, "tenant", "24", { 42, 7, 1,
			ArchiveFact{ FactKind::About, 0, 0, std::string(4096, 'x') } }).has_value());
	}

	const auto expectFailure = [&](int account, const auto &readKey) {
		const auto before = source.cancelled;
		try {
			(void)ReadProfileArchive(source, "tenant", readKey, account, 7);
		} catch (const std::runtime_error &) {
			Check(!source.active && source.cancelled == before + 1);
			return;
		}
		Check(false);
	};
	expectFailure(43, key);
	expectFailure(42, std::string(32, 'x'));
	source.failEnd = true;
	expectFailure(42, key);
	source.failEnd = false;
	source.rows.back().id = "07";
	expectFailure(42, key);
	source.rows.back().id = "06";
	source.rows.back().ciphertext.back() ^= 1;
	expectFailure(42, key);
}
