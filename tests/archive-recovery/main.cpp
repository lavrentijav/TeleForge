#include "tfc/features/sync/teleforge_archive_connector.h"
#include "tfc/features/sync/teleforge_archive_recovery_sqlite.h"
#include "tfc/features/sync/teleforge_profile_archive.h"
#include "tfc/libs/sqlite/sqlite3.h"

#include <chrono>
#include <cstring>
#include <filesystem>
#include "tfc/features/sync/teleforge_archive_recovery_crypto.h"
#include "tfc/features/sync/teleforge_archive_crypto.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <utility>

using namespace TeleForge::Cloud;

void Check(bool value) {
	if (!value) {
		std::cerr << "archive recovery test failed\n";
		std::exit(1);
	}
}

template <typename Callback>
void Throws(Callback callback) {
	try { callback(); } catch (const std::exception &) { return; }
	Check(false);
}

class TestConnector final : public ArchiveConnector {
public:
	void ensureSchema() override { Check(false); }
	void insert(const std::string &, const OutboxEntry &) override { Check(false); }
	void beginRecovery(const std::string &tenant) override {
		Check(!active && tenant == std::string(64, 'a'));
		active = true;
		offset = 0;
	}
	std::vector<OutboxEntry> nextRecoveryPage(int limit) override {
		Check(active && limit > 0 && limit <= 8);
		// Deliver one row per page to exercise both readers across boundaries.
		if (offset == rows.size()) return {};
		return { rows[offset++] };
	}
	void endRecovery() override {
		Check(active && offset == rows.size());
		if (failEnd) throw std::runtime_error("source commit failed");
		active = false;
		++completed;
	}
	void cancelRecovery() noexcept override { active = false; ++cancelled; }

	std::vector<OutboxEntry> rows;
	bool active = false;
	std::size_t offset = 0;
	bool failEnd = true;
	int completed = 0;
	int cancelled = 0;
};

void TestStaging() {
	namespace fs = std::filesystem;
	const auto root = fs::current_path() / ("tf-archive-test-" + std::to_string(
		std::chrono::steady_clock::now().time_since_epoch().count()));
	Check(fs::create_directory(root));
	struct Cleanup {
		fs::path path;
		~Cleanup() { std::error_code error; fs::remove_all(path, error); }
	} cleanup{ root };
	const auto directory = root / "staging";
	const auto key = std::string(32, 'k');
	const auto tenant = std::string(64, 'a');
	const auto otherTenant = std::string(64, 'b');
	ArchiveEvent event;
	event.kind = ArchiveEventKind::DeletedMessage;
	event.accountId = 42;
	event.dialogId = -8;
	event.messageId = 7;
	event.text = std::string("a\0b", 3);
	event.textEntities = { 0, 255 };
	auto &snapshot = event.snapshot.emplace();
	snapshot.userId = 42;
	snapshot.fakeId = -123;
	snapshot.replyForumTopic = true;
	snapshot.replySerialized = { 255, 0, 9 };
	snapshot.documentAttributesSerialized = { 6, 0, 42 };
	snapshot.contentHash = "last-field";
	const auto encoded = EncodeArchiveEvent(event);
	Check(bool(encoded));
	const auto seal = [&](std::string id, const auto &plain, const std::string &scope) {
		auto sealed = ArchiveCrypto::Encrypt(key, scope, id, 1, plain);
		Check(bool(sealed));
		return OutboxEntry{ std::move(id), 1, std::move(*sealed) };
	};
	const auto a = seal("a", *encoded, tenant);
	const auto b = seal("b", *encoded, tenant);
	const auto stage = [&](std::vector<OutboxEntry> rows, std::uint64_t account,
			const std::string &scope, const std::string &readKey) {
		std::size_t i = 0;
		return StageArchiveRecovery(directory, account, scope, readKey, 1, [&](int limit) {
			Check(limit == 1);
			return i < rows.size() ? std::vector<OutboxEntry>{ rows[i++] } : std::vector<OutboxEntry>();
		});
	};
	auto observed = event;
	observed.kind = ArchiveEventKind::ObservedMessage;
	const auto observedBytes = EncodeArchiveEvent(observed);
	Check(bool(observedBytes));
	const auto ordinary = seal("ordinary", *observedBytes, tenant);
	const auto first = stage({ a, a }, 42, tenant, key);
	Check(first.inserted == 1 && first.duplicates == 1);
	const auto retry = stage({ a }, 42, tenant, key);
	Check(retry.inserted == 0 && retry.duplicates == 1);
	Throws([&] { stage({ b, seal("a", *encoded, tenant) }, 42, tenant, key); });
	Throws([&] { stage({ a }, 42, tenant, std::string(32, 'x')); });
	Throws([&] { stage({ a }, 43, tenant, key); });
	Throws([&] { stage({ a }, 42, otherTenant, key); });
	auto tampered = a;
	tampered.ciphertext.back() ^= 1;
	Throws([&] { stage({ b, tampered }, 42, tenant, key); });
	auto partial = event;
	partial.snapshot.reset();
	Throws([&] { stage({ b, seal("partial", *EncodeArchiveEvent(partial), tenant) }, 42, tenant, key); });
	auto malformed = *encoded;
	malformed.pop_back();
	Throws([&] { stage({ b, seal("malformed", malformed, tenant) }, 42, tenant, key); });
	int pages = 0;
	Throws([&] { (void)StageArchiveRecovery(directory, 42, tenant, key, 1, [&](int) {
		if (++pages == 1) return std::vector<OutboxEntry>{ b };
		throw std::runtime_error("source failure");
	}); });
	Check(pages == 2);
	auto archive = TestConnector();
	archive.rows = { b };
	const auto stageFromConnector = [&](const std::string &readKey) {
		return StageArchiveRecovery(directory, 42, tenant, readKey, 1, archive);
	};
	Throws([&] { stageFromConnector(std::string(32, 'x')); });
	Check(!archive.active && archive.cancelled == 1 && archive.completed == 0);
	Throws([&] { stageFromConnector(key); });
	Check(!archive.active && archive.cancelled == 2 && archive.completed == 0);
	archive.failEnd = false;
	Check(stageFromConnector(key).inserted == 1);
	Check(!archive.active && archive.cancelled == 2 && archive.completed == 1);
	Check(stage({ seal("a", *encoded, otherTenant) }, 42, otherTenant, key).inserted == 1);

	const auto mixed = stage({ a, ordinary, ordinary }, 42, tenant, key);
	Check(mixed.inserted == 1 && mixed.duplicates == 2);
	observed.snapshot.reset();
	Check(!EncodeArchiveEvent(observed));
	auto invalid = *observedBytes;
	invalid[5] = 255;
	Throws([&] { stage({ seal("unknown", invalid, tenant) }, 42, tenant, key); });

	sqlite3 *db = nullptr;
	const auto file = directory / "archive-staging.sqlite3";
	Check(sqlite3_open_v2(file.string().c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
	sqlite3_stmt *stmt = nullptr;
	Check(sqlite3_prepare_v2(db, "SELECT event_v2 FROM recovered_archive_events ORDER BY event_id", -1, &stmt, nullptr) == SQLITE_OK);
	for (auto i = 0; i != 3; ++i) {
		Check(sqlite3_step(stmt) == SQLITE_ROW);
		Check(sqlite3_column_bytes(stmt, 0) == int(encoded->size()));
		Check(std::memcmp(sqlite3_column_blob(stmt, 0), encoded->data(), encoded->size()) == 0);
	}
	Check(sqlite3_step(stmt) == SQLITE_ROW);
	Check(sqlite3_column_bytes(stmt, 0) == int(observedBytes->size()));
	Check(std::memcmp(sqlite3_column_blob(stmt, 0), observedBytes->data(), observedBytes->size()) == 0);
	Check(sqlite3_step(stmt) == SQLITE_DONE);
	Check(sqlite3_finalize(stmt) == SQLITE_OK);
	Check(sqlite3_close(db) == SQLITE_OK);

	const auto profile = SealProfileArchiveEvent(key, tenant, "profile",
		{ 42, 7, 100, ProfileSnapshot{ "Ada", "Lovelace", "ada" } });
	const auto presence = SealProfileArchiveEvent(key, tenant, "status",
		{ 42, 7, 101, ExactPresence{ ExactOffline{ 90 } } });
	const auto foreign = SealProfileArchiveEvent(key, tenant, "foreign",
		{ 43, 7, 100, ProfileSnapshot{} });
	Check(profile && presence && foreign);
	auto corruptProfile = *profile;
	corruptProfile.id = "renamed";
	Throws([&] { stage({ b, corruptProfile }, 42, tenant, key); });
	Throws([&] { stage({ b, *foreign }, 42, tenant, key); });
	auto unknown = *profile;
	unknown.version = 3;
	Throws([&] { stage({ b, unknown }, 42, tenant, key); });
	const auto malformedProfile = ArchiveCrypto::Encrypt(key, tenant, "bad", kProfileArchiveVersion, *encoded);
	Check(bool(malformedProfile));
	Throws([&] { stage({ b, { "bad", kProfileArchiveVersion, *malformedProfile } }, 42, tenant, key); });

	archive.rows = { a, ordinary, *profile, *presence };
	const auto view = ReadProfileArchive(archive, tenant, key, 42, 7);
	Check(view.profile && std::get<ProfileSnapshot>(view.profile->value).username == "ada");
	Check(view.presence && view.lastExactOffline);
	Check(std::get<ExactOffline>(std::get<ExactPresence>(view.presence->value)).wasOnline == 90);

	archive.failEnd = true;
	Throws([&] { stageFromConnector(key); });
	archive.failEnd = false;
	const auto stagedMixed = stageFromConnector(key);
	Check(stagedMixed.inserted == 2 && stagedMixed.duplicates == 2);
	const auto stagedAgain = stageFromConnector(key);
	Check(stagedAgain.inserted == 0 && stagedAgain.duplicates == 4);

	// Check that staging preserved the authenticated profile and presence bytes.
	Check(sqlite3_open_v2(file.string().c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
	Check(sqlite3_prepare_v2(db, "SELECT event_id,envelope_version,event_v2 FROM recovered_archive_events "
		"WHERE envelope_version=2 ORDER BY event_id", -1, &stmt, nullptr) == SQLITE_OK);
	for (const auto row : { &*profile, &*presence }) {
		const auto bytes = ArchiveCrypto::Decrypt(key, tenant, row->id, row->version, row->ciphertext);
		Check(bool(bytes));
		Check(sqlite3_step(stmt) == SQLITE_ROW);
		Check(sqlite3_column_bytes(stmt, 0) == int(row->id.size()));
		Check(std::memcmp(sqlite3_column_blob(stmt, 0), row->id.data(), row->id.size()) == 0);
		Check(sqlite3_column_int(stmt, 1) == row->version);
		Check(sqlite3_column_bytes(stmt, 2) == int(bytes->size()));
		Check(std::memcmp(sqlite3_column_blob(stmt, 2), bytes->data(), bytes->size()) == 0);
	}
	Check(sqlite3_step(stmt) == SQLITE_DONE);
	Check(sqlite3_finalize(stmt) == SQLITE_OK);
	Check(sqlite3_close(db) == SQLITE_OK);

	const auto unrelated = root / "unrelated";
	Check(fs::create_directory(unrelated));
	Check(sqlite3_open((unrelated / file.filename()).string().c_str(), &db) == SQLITE_OK);
	Check(sqlite3_exec(db, "CREATE TABLE live_messages(id INTEGER)", nullptr, nullptr, nullptr) == SQLITE_OK);
	Check(sqlite3_close(db) == SQLITE_OK);
	bool read = false;
	Throws([&] { (void)StageArchiveRecovery(unrelated, 42, tenant, key, 1, [&](int) {
		read = true;
		return std::vector<OutboxEntry>{ a };
	}); });
	Check(!read);
}

void TestRecovery() {
	ArchiveEvent event;
	event.accountId = 42;
	event.dialogId = -8;
	event.messageId = 7;
	event.text = "partial";
	const auto encoded = EncodeArchiveEvent(event);
	Check(bool(encoded));
	std::vector<OutboxEntry> rows = {
		{ "a", 1, *encoded }, { "b", 1, *encoded }, { "c", 1, *encoded }
	};
	std::size_t offset = 0;
	int opens = 0;
	bool reject = false;
	ArchiveRecovery recovery(
		[&](int limit) {
			std::vector<OutboxEntry> result;
			while (offset < rows.size() && result.size() < std::size_t(limit)) {
				result.push_back(rows[offset++]);
			}
			return result;
		}, 42, 2,
		[&](const OutboxEntry &entry) -> std::optional<std::vector<std::uint8_t>> {
			++opens;
			if (reject || entry.version != 1) return std::nullopt;
			return entry.ciphertext;
		});
	const auto first = recovery.next();
	Check(first && first->id == "a" && first->event.text == "partial");
	reject = true;
	Throws([&] { (void)recovery.next(); });
	Throws([&] { (void)recovery.next(); });
	Check(offset == 2 && opens == 3);
	reject = false;
	Check(recovery.next()->id == "b");
	Check(recovery.next()->id == "c");
	Check(!recovery.next() && !recovery.next());

	int fetches = 0;
	int mode = 0;
	ArchiveRecovery bad([&](int) {
		++fetches;
		return std::vector<OutboxEntry>{{ "x", 1, *encoded }};
	}, 42, 1, [&](const OutboxEntry &entry) -> std::optional<std::vector<std::uint8_t>> {
		if (mode == 0) return std::nullopt;
		if (mode == 1) return std::vector<std::uint8_t>{ 0 };
		if (mode == 2) {
			auto other = event;
			other.accountId = 43;
			return EncodeArchiveEvent(other);
		}
		return entry.ciphertext;
	});
	for (mode = 0; mode != 3; ++mode) Throws([&] { (void)bad.next(); });
	Check(fetches == 1);
	Check(bad.next()->id == "x");

	int attempts = 0;
	ArchiveRecovery source([&](int) -> std::vector<OutboxEntry> {
		if (++attempts == 1) throw std::runtime_error("source");
		return {};
	}, 42, 1, [](const OutboxEntry &) -> std::optional<std::vector<std::uint8_t>> { return {}; });
	Throws([&] { (void)source.next(); });
	Check(!source.next() && attempts == 2);
	const auto key = std::string(32, 'k');
	const auto tenant = std::string(64, 'a');
	const auto sealed = ArchiveCrypto::Encrypt(key, tenant, "event-1", 1, *encoded);
	Check(bool(sealed));
	const OutboxEntry valid{ "event-1", 1, *sealed };
	auto checkEncrypted = [&](OutboxEntry row, std::string readTenant, std::string readKey, bool success) {
		int pages = 0;
		ArchiveRecovery reader([&](int) {
			++pages;
			return pages == 1 ? std::vector<OutboxEntry>{ row, valid } : std::vector<OutboxEntry>();
		}, 42, 2, MakeArchiveRecoveryOpen(readKey, readTenant));
		if (success) {
			const auto result = reader.next();
			Check(result && result->id == valid.id && result->event.text == event.text);
			Check(reader.next()->id == valid.id);
			Check(!reader.next());
		} else {
			// Neither attempt returns an event or advances to the valid second row.
			Throws([&] { (void)reader.next(); });
			Throws([&] { (void)reader.next(); });
			Check(pages == 1);
		}
	};
	checkEncrypted(valid, tenant, key, true);
	checkEncrypted(valid, std::string(64, 'b'), key, false);
	checkEncrypted(valid, tenant, std::string(32, 'x'), false);
	auto changed = valid; changed.id = "event-2";
	checkEncrypted(changed, tenant, key, false);
	changed = valid; changed.version = 2;
	checkEncrypted(changed, tenant, key, false);
	changed = valid; changed.version = -1;
	checkEncrypted(changed, tenant, key, false);
	changed = valid; changed.ciphertext[17] ^= 1;
	checkEncrypted(changed, tenant, key, false);
	changed = valid; changed.ciphertext.back() ^= 1;
	checkEncrypted(changed, tenant, key, false);
	auto otherAccount = event;
	otherAccount.accountId = 43;
	const auto otherEncoded = EncodeArchiveEvent(otherAccount);
	Check(bool(otherEncoded));
	const auto otherSealed = ArchiveCrypto::Encrypt(key, tenant, valid.id, 1, *otherEncoded);
	Check(bool(otherSealed));
	checkEncrypted({ valid.id, 1, *otherSealed }, tenant, key, false);
	const auto invalidSealed = ArchiveCrypto::Encrypt(key, tenant, valid.id, 1, { 0 });
	Check(bool(invalidSealed));
	checkEncrypted({ valid.id, 1, *invalidSealed }, tenant, key, false);
	const auto versionTwo = ArchiveCrypto::Encrypt(key, tenant, valid.id, 2, *encoded);
	Check(bool(versionTwo));
	checkEncrypted({ valid.id, 2, *versionTwo }, tenant, key, false);
	Throws([&] { (void)MakeArchiveRecoveryOpen("short", tenant); });
	Throws([&] { (void)MakeArchiveRecoveryOpen(key, ""); });

	Throws([&] { ArchiveRecovery invalid({}, 42, 1, {}); });
	Throws([&] { ArchiveRecovery invalid([](int) { return std::vector<OutboxEntry>(); }, 42, 9,
		[](const OutboxEntry &) -> std::optional<std::vector<std::uint8_t>> { return {}; }); });
}

int main() {
	try {
		TestStaging();
		TestRecovery();
	} catch (const std::exception &e) {
		std::cerr << e.what() << '\n';
		return 1;
	}
}
