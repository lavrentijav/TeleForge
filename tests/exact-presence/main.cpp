#include "tfc/features/spy/exact_presence_store.h"
#include "tfc/libs/sqlite/sqlite3.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>

using namespace TeleForge::Spy;

ExactPresenceReadResult Read(ExactPresenceStore &store, int account, int user) {
	auto promise = std::make_shared<std::promise<ExactPresenceReadResult>>();
	auto future = promise->get_future();
	store.readLatest(account, user, [promise](ExactPresenceReadResult result) {
		promise->set_value(std::move(result));
	});
	assert(future.wait_for(std::chrono::seconds(8)) == std::future_status::ready);
	return future.get();
}

int main(int argc, char **argv) {
	assert(argc == 2);
	const auto path = std::string(argv[1]);
	std::atomic<int> errors = 0;
	{
		auto store = ExactPresenceStore(path, [&](const std::string &) { ++errors; });
		store.append({ 1, 8, 100, 90, false });
		store.append({ 2, 8, 101, 0, true });
		store.append({ 1, 8, 102, 0, false });
	}
	assert(errors == 0);
	{
		auto reopened = ExactPresenceStore(path, [&](const std::string &) { ++errors; });
		reopened.append({ 3, 7, 103, 0, true });
	}
	assert(errors == 0);
	sqlite3 *db = nullptr;
	assert(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
	sqlite3_stmt *statement = nullptr;
	assert(sqlite3_prepare_v2(db,
		"SELECT account_id,user_id,observed_at,kind,last_online "
		"FROM exact_presence_observations ORDER BY id", -1, &statement, nullptr) == SQLITE_OK);
	assert(sqlite3_step(statement) == SQLITE_ROW);
	assert(sqlite3_column_int(statement, 0) == 1);
	assert(sqlite3_column_int(statement, 1) == 8);
	assert(sqlite3_column_int(statement, 2) == 100);
	assert(sqlite3_column_int(statement, 3) == 0);
	assert(sqlite3_column_int(statement, 4) == 90);
	assert(sqlite3_step(statement) == SQLITE_ROW);
	assert(sqlite3_column_int(statement, 0) == 2);
	assert(sqlite3_column_int(statement, 3) == 1);
	assert(sqlite3_column_type(statement, 4) == SQLITE_NULL);
	assert(sqlite3_step(statement) == SQLITE_ROW);
	assert(sqlite3_column_int(statement, 0) == 3);
	assert(sqlite3_step(statement) == SQLITE_DONE);
	sqlite3_finalize(statement);
	{
		auto store = ExactPresenceStore(path, [&](const std::string &) { ++errors; });
		auto first = Read(store, 1, 8);
		assert(first.error.empty() && first.observation && !first.fromPending);
		assert(first.observation->observedAt == 100 && first.observation->lastOnline == 90);
		auto second = Read(store, 2, 8);
		assert(second.error.empty() && second.observation && second.observation->online);
		auto missing = Read(store, 2, 7);
		assert(missing.error.empty() && !missing.observation);
		auto invalid = Read(store, 0, 8);
		assert(!invalid.error.empty() && !invalid.observation);
	}
	assert(sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK);
	{
		const auto previousErrors = errors.load();
		auto store = ExactPresenceStore(path, [&](const std::string &) { ++errors; });
		store.append({ 1, 8, 100, 91, false });
		store.append({ 1, 8, 100, 92, false });
		store.append({ 3, 7, 99, 80, false });
		std::this_thread::sleep_for(std::chrono::milliseconds(1400));
		assert(errors > previousErrors);
		auto latest = Read(store, 1, 8);
		assert(latest.error.empty() && latest.observation && latest.fromPending);
		assert(latest.observation->lastOnline == 92);
		auto other = Read(store, 2, 8);
		assert(other.error.empty() && other.observation && !other.fromPending);
		assert(other.observation->online);
		auto newerStored = Read(store, 3, 7);
		assert(newerStored.error.empty() && newerStored.observation && !newerStored.fromPending);
		assert(newerStored.observation->observedAt == 103);
		assert(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
	}
	assert(sqlite3_exec(db, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr) == SQLITE_OK);
	{
		auto store = ExactPresenceStore(path, [&](const std::string &) { ++errors; });
		const auto started = std::chrono::steady_clock::now();
		store.append({ 1, 9, 110, 100, false });
		assert(std::chrono::steady_clock::now() - started < std::chrono::milliseconds(500));
		std::this_thread::sleep_for(std::chrono::milliseconds(1400));
		assert(errors > 0);
		auto locked = Read(store, 1, 9);
		assert(!locked.error.empty() && locked.fromPending && locked.observation);
		assert(locked.observation->lastOnline == 100);
		auto noCandidate = Read(store, 2, 9);
		assert(!noCandidate.error.empty() && !noCandidate.observation);
		assert(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
		std::this_thread::sleep_for(std::chrono::milliseconds(2300));
	}
	assert(sqlite3_prepare_v2(db, "SELECT count(*) FROM exact_presence_observations", -1, &statement, nullptr) == SQLITE_OK);
	assert(sqlite3_step(statement) == SQLITE_ROW);
	assert(sqlite3_column_int(statement, 0) == 7);
	sqlite3_finalize(statement);
	assert(sqlite3_exec(db, "PRAGMA user_version=99", nullptr, nullptr, nullptr) == SQLITE_OK);
	sqlite3_close(db);
	const auto before = errors.load();
	std::promise<ExactPresenceReadResult> shutdownRead;
	auto shutdownResult = shutdownRead.get_future();
	{
		auto store = ExactPresenceStore(path, [&](const std::string &) { ++errors; });
		store.append({ 1, 9, 120, 100, false });
		store.readLatest(1, 9, [&](ExactPresenceReadResult result) {
			shutdownRead.set_value(std::move(result));
		});
	}
	assert(shutdownResult.wait_for(std::chrono::seconds(1)) == std::future_status::ready);
	auto failed = shutdownResult.get();
	assert(!failed.error.empty() && failed.fromPending && failed.observation);
	assert(failed.observation->observedAt == 120);
	assert(errors > before);
	assert(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
	assert(sqlite3_prepare_v2(db, "SELECT count(*) FROM exact_presence_observations", -1, &statement, nullptr) == SQLITE_OK);
	assert(sqlite3_step(statement) == SQLITE_ROW);
	assert(sqlite3_column_int(statement, 0) == 7);
	sqlite3_finalize(statement);
	sqlite3_close(db);

	const auto foreign = path + ".foreign";
	assert(sqlite3_open(foreign.c_str(), &db) == SQLITE_OK);
	assert(sqlite3_exec(db, "CREATE TABLE important(value); INSERT INTO important VALUES(42)", nullptr, nullptr, nullptr) == SQLITE_OK);
	sqlite3_close(db);
	const auto beforeForeign = errors.load();
	{
		auto store = ExactPresenceStore(foreign, [&](const std::string &) { ++errors; });
		store.append({ 1, 9, 120, 100, false });
	}
	assert(errors > beforeForeign);
	assert(sqlite3_open(foreign.c_str(), &db) == SQLITE_OK);
	assert(sqlite3_prepare_v2(db, "SELECT value FROM important", -1, &statement, nullptr) == SQLITE_OK);
	assert(sqlite3_step(statement) == SQLITE_ROW);
	assert(sqlite3_column_int(statement, 0) == 42);
	sqlite3_finalize(statement);
	assert(sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &statement, nullptr) == SQLITE_OK);
	assert(sqlite3_step(statement) == SQLITE_ROW);
	assert(sqlite3_column_int(statement, 0) == 0);
	sqlite3_finalize(statement);
	sqlite3_close(db);
}
