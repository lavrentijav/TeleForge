#include "tfc/features/sync/teleforge_cloud_outbox.h"
#include "tfc/libs/sqlite/sqlite3.h"

#include <atomic>
#include <filesystem>
#include <thread>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace TeleForge::Cloud;

void Require(bool condition) {
	if (!condition) throw std::runtime_error("test assertion failed");
}
template <typename F> void Throws(F f) {
	try { f(); } catch (const std::exception &) { return; }
	throw std::runtime_error("expected exception");
}
void Rejects(Outbox &box, const OutboxEntry &entry, const std::string &expected) {
	try {
		box.enqueue(entry);
	} catch (const std::invalid_argument &e) {
		if (e.what() != expected) {
			throw std::runtime_error("expected: " + expected + "; got: " + e.what());
		}
		return;
	}
	throw std::runtime_error("expected outbox rejection: " + expected);
}
void Sql(sqlite3 *db, const char *sql) {
	if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db));
}

int main() {
	const auto dir = std::filesystem::temp_directory_path() / ("teleforge-outbox-test-" + Outbox::NewId());
	try {
		Require(std::filesystem::create_directory(dir));
		const auto path = (dir / "outbox.db").string();
		const auto first = OutboxEntry{ Outbox::NewId(), 1, { 0, 1, 2, 255 } };
		const auto second = OutboxEntry{ Outbox::NewId(), 2, { 42, 0, 44 } };
		{
			auto box = Outbox::Create(path);
			Throws([&] { Outbox::Create(path); });
			box.enqueue(first);
			box.enqueue(first);
			Throws([&] { box.enqueue({ first.id, 1, { 9 } }); });
			Throws([&] { box.enqueue({ first.id, 2, first.ciphertext }); });
			Rejects(box, { "invalid", 1, { 1 } }, "invalid outbox entry: id");
			Rejects(box, { second.id, 0, { 1 } }, "invalid outbox entry: version");
			Rejects(box, { second.id, -1, { 1 } }, "invalid outbox entry: version");
			Rejects(box, { second.id, 1, {} }, "invalid outbox entry: empty ciphertext");
			const auto pending = box.pending(10);
			Require(pending.size() == 1 && pending[0].id == first.id
				&& pending[0].version == first.version && pending[0].ciphertext == first.ciphertext);
		}
		{
			auto box = Outbox::Open(path);
			Require(box.pending(1).at(0).id == first.id);
			Require(box.pending(1).at(0).ciphertext == first.ciphertext);
			box.enqueue(second);
			Require(box.pending(1).at(0).id == first.id);
			sqlite3 *raw = nullptr;
			Require(sqlite3_open(path.c_str(), &raw) == SQLITE_OK);
			Sql(raw, "CREATE TRIGGER fail_delete BEFORE UPDATE ON outbox BEGIN SELECT RAISE(ABORT, 'failure'); END");
			Throws([&] { box.ack(first.id); });
			Require(box.pending(10).size() == 2);
			Sql(raw, "DROP TRIGGER fail_delete");
			Sql(raw, "CREATE TRIGGER fail_insert BEFORE INSERT ON outbox BEGIN SELECT RAISE(ABORT, 'failure'); END");
			Throws([&] { box.enqueue({ Outbox::NewId(), 1, { 5 } }); });
			Require(box.pending(10).size() == 2);
			Sql(raw, "DROP TRIGGER fail_insert");
			Sql(raw, "BEGIN IMMEDIATE");
			Throws([&] { box.ack(first.id); });
			Throws([&] { box.enqueue({ Outbox::NewId(), 1, { 7 } }); });
			Sql(raw, "ROLLBACK");
			Require(box.pending(10).size() == 2);
			box.enqueue(second);
			Require(sqlite3_close(raw) == SQLITE_OK);
			box.ack(first.id);
			box.ack(first.id);
			Throws([&] { box.enqueue(first); });
			Throws([&] { box.enqueue({ first.id, 1, { 9 } }); });
			auto other = Outbox::Open(path);
			Throws([&] { other.enqueue(first); });
			Require(other.pending(10).size() == 1);
		}
		{
			auto box = Outbox::Open(path);
			const auto pending = box.pending(10);
			Require(pending.size() == 1 && pending[0].id == second.id && pending[0].version == 2 && pending[0].ciphertext == second.ciphertext);
			box.ack(second.id);
			Require(box.pending(10).empty());
		}
		{
			const auto concurrent = OutboxEntry{ Outbox::NewId(), 3, { 7, 8 } };
			std::atomic<int> failures = 0;
			auto enqueue = [&] {
				try {
					auto box = Outbox::Open(path);
					box.enqueue(concurrent);
				} catch (const std::exception &) { ++failures; }
			};
			std::thread a(enqueue), b(enqueue);
			a.join();
			b.join();
			Require(failures == 0);
			auto box = Outbox::Open(path);
			Require(box.pending(10).size() == 1);
			box.ack(concurrent.id);
			Throws([&] { box.enqueue(concurrent); });
		}
		const auto legacy = (dir / "legacy.db").string();
		sqlite3 *old = nullptr;
		Require(sqlite3_open(legacy.c_str(), &old) == SQLITE_OK);
		Sql(old, "PRAGMA application_id=1413890882; PRAGMA user_version=1; CREATE TABLE outbox (id TEXT NOT NULL UNIQUE, version INTEGER NOT NULL, ciphertext BLOB NOT NULL); INSERT INTO outbox VALUES('00000000-0000-4000-8000-000000000000', 1, x'0102')");
		Require(sqlite3_close(old) == SQLITE_OK);
		{
			auto migrated = Outbox::Open(legacy);
			auto another = Outbox::Open(legacy);
			Require(migrated.pending(10).size() == 1);
			migrated.ack("00000000-0000-4000-8000-000000000000");
			migrated.enqueue(first);
			another.enqueue(first);
			another.ack(first.id);
			Throws([&] { migrated.enqueue(first); });
			Require(migrated.pending(10).empty());
		}
		const auto foreign = (dir / "foreign.db").string();
		sqlite3 *raw = nullptr;
		Require(sqlite3_open(foreign.c_str(), &raw) == SQLITE_OK);
		Sql(raw, "CREATE TABLE keep_me(value TEXT); INSERT INTO keep_me VALUES('untouched')");
		Require(sqlite3_close(raw) == SQLITE_OK);
		Throws([&] { Outbox::Open(foreign); });
		Throws([&] { Outbox::Create(foreign); });
		Require(sqlite3_open(foreign.c_str(), &raw) == SQLITE_OK);
		sqlite3_stmt *stmt = nullptr;
		Require(sqlite3_prepare_v2(raw, "SELECT value FROM keep_me", -1, &stmt, nullptr) == SQLITE_OK);
		Require(sqlite3_step(stmt) == SQLITE_ROW);
		Require(std::string(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0))) == "untouched");
		sqlite3_finalize(stmt);
		sqlite3_close(raw);
		std::filesystem::remove_all(dir);
		std::cout << "outbox tests passed\n";
		return 0;
	} catch (const std::exception &e) {
		std::cerr << "outbox test failed: " << e.what() << " (files: " << dir.string() << ")\n";
		return 1;
	}
}
