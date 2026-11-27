#include "tfc/features/spy/exact_presence_store.h"

#include "tfc/libs/sqlite/sqlite3.h"

#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

namespace TeleForge::Spy {
namespace {

bool Exec(sqlite3 *db, const char *sql, std::string &error) {
	char *message = nullptr;
	const auto result = sqlite3_exec(db, sql, nullptr, nullptr, &message);
	if (result != SQLITE_OK) {
		error = message ? message : sqlite3_errmsg(db);
		sqlite3_free(message);
		return false;
	}
	return true;
}

bool Initialize(sqlite3 *db, std::string &error) {
	sqlite3_stmt *statement = nullptr;
	if (sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &statement, nullptr) != SQLITE_OK) {
		error = sqlite3_errmsg(db);
		return false;
	}
	const auto result = sqlite3_step(statement);
	const auto version = (result == SQLITE_ROW) ? sqlite3_column_int(statement, 0) : -1;
	sqlite3_finalize(statement);
	if (version != 0 && version != 1) {
		error = "Unsupported exact presence database schema version: " + std::to_string(version);
		return false;
	}
	if (version == 1) {
		return true;
	}
	if (sqlite3_prepare_v2(db,
			"SELECT 1 FROM sqlite_master WHERE name NOT LIKE 'sqlite_%' LIMIT 1",
			-1, &statement, nullptr) != SQLITE_OK) {
		error = sqlite3_errmsg(db);
		return false;
	}
	const auto existing = sqlite3_step(statement);
	sqlite3_finalize(statement);
	if (existing != SQLITE_DONE) {
		error = "Refusing to initialize a non-empty unversioned database";
		return false;
	}
	return Exec(db,
		"BEGIN IMMEDIATE;"
		"CREATE TABLE exact_presence_observations ("
		"id INTEGER PRIMARY KEY, account_id INTEGER NOT NULL, "
		"user_id INTEGER NOT NULL, observed_at INTEGER NOT NULL, "
		"kind INTEGER NOT NULL CHECK(kind IN (0,1)), last_online INTEGER, "
		"CHECK((kind=1 AND last_online IS NULL) OR "
		"(kind=0 AND last_online IS NOT NULL)));"
		"CREATE INDEX exact_presence_lookup ON "
		"exact_presence_observations(account_id,user_id,observed_at);"
		"PRAGMA user_version=1; COMMIT;", error);
}

bool Write(sqlite3 *db, const std::vector<ExactPresenceObservation> &batch, std::string &error) {
	if (!Exec(db, "BEGIN IMMEDIATE", error)) {
		return false;
	}
	sqlite3_stmt *statement = nullptr;
	auto ok = sqlite3_prepare_v2(db,
		"INSERT INTO exact_presence_observations "
		"(account_id,user_id,observed_at,kind,last_online) VALUES (?,?,?,?,?)",
		-1, &statement, nullptr) == SQLITE_OK;
	if (!ok) {
		error = sqlite3_errmsg(db);
	}
	for (const auto &item : batch) {
		if (!ok) break;
		sqlite3_bind_int64(statement, 1, item.accountId);
		sqlite3_bind_int64(statement, 2, item.userId);
		sqlite3_bind_int64(statement, 3, item.observedAt);
		sqlite3_bind_int(statement, 4, item.online ? 1 : 0);
		if (item.online) {
			sqlite3_bind_null(statement, 5);
		} else {
			sqlite3_bind_int64(statement, 5, item.lastOnline);
		}
		ok = sqlite3_step(statement) == SQLITE_DONE;
		if (!ok) error = sqlite3_errmsg(db);
		sqlite3_reset(statement);
		sqlite3_clear_bindings(statement);
	}
	sqlite3_finalize(statement);
	if (ok) ok = Exec(db, "COMMIT", error);
	if (!ok) sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
	return ok;
}

ExactPresenceReadResult ReadLatest(
		sqlite3 *db,
		std::int64_t accountId,
		std::int64_t userId,
		std::optional<ExactPresenceObservation> pending) {
	const auto fromPending = pending.has_value();
	auto result = ExactPresenceReadResult{ std::move(pending), {}, fromPending };
	sqlite3_stmt *statement = nullptr;
	if (sqlite3_prepare_v2(db,
			"SELECT observed_at,kind,last_online FROM exact_presence_observations "
			"WHERE account_id=? AND user_id=? ORDER BY observed_at DESC,id DESC LIMIT 1",
			-1, &statement, nullptr) != SQLITE_OK) {
		result.error = sqlite3_errmsg(db);
		return result;
	}
	sqlite3_bind_int64(statement, 1, accountId);
	sqlite3_bind_int64(statement, 2, userId);
	const auto step = sqlite3_step(statement);
	if (step == SQLITE_ROW) {
		const auto observedAt = sqlite3_column_int64(statement, 0);
		const auto kind = sqlite3_column_int(statement, 1);
		if ((kind != 0 && kind != 1)
			|| (kind == 0 && sqlite3_column_type(statement, 2) == SQLITE_NULL)
			|| (kind == 1 && sqlite3_column_type(statement, 2) != SQLITE_NULL)) {
			result.error = "Invalid exact presence observation in database";
		} else if (!result.observation || observedAt > result.observation->observedAt) {
			result.fromPending = false;
			result.observation = ExactPresenceObservation{
				accountId, userId, observedAt,
				(kind == 0) ? sqlite3_column_int64(statement, 2) : 0,
				kind == 1,
			};
		}
	} else if (step != SQLITE_DONE) {
		result.error = sqlite3_errmsg(db);
	}
	sqlite3_finalize(statement);
	return result;
}

} // namespace

ExactPresenceStore::ExactPresenceStore(std::string path, ErrorHandler error)
: _path(std::move(path))
, _error(std::move(error))
, _thread([this] { run(); }) {
}

ExactPresenceStore::~ExactPresenceStore() {
	{
		const auto lock = std::lock_guard(_mutex);
		_stopping = true;
	}
	_wake.notify_one();
	_thread.join();
}

void ExactPresenceStore::append(ExactPresenceObservation observation) {
	if (observation.accountId <= 0 || observation.userId <= 0
		|| observation.observedAt <= 0 || (!observation.online && observation.lastOnline <= 0)) {
		return;
	}
	{
		const auto lock = std::lock_guard(_mutex);
		_pending.push_back(observation);
		_pendingByPeer[{ observation.accountId, observation.userId }]
			[observation.observedAt].push_back(observation);
	}
	_wake.notify_one();
}

void ExactPresenceStore::readLatest(
		std::int64_t accountId,
		std::int64_t userId,
		std::function<void(ExactPresenceReadResult)> callback) {
	if (!callback) return;
	{
		const auto lock = std::lock_guard(_mutex);
		_reads.push_back({ accountId, userId, std::move(callback) });
	}
	_wake.notify_one();
}

void ExactPresenceStore::run() {
	sqlite3 *db = nullptr;
	auto lastWasRead = false;
	for (;;) {
		auto batch = std::vector<ExactPresenceObservation>();
		auto read = std::optional<ReadRequest>();
		auto pending = std::optional<ExactPresenceObservation>();
		{
			auto lock = std::unique_lock(_mutex);
			_wake.wait(lock, [this] { return _stopping || !_pending.empty() || !_reads.empty(); });
			if (_pending.empty() && _reads.empty() && _stopping) break;
			if (!_reads.empty() && (!lastWasRead || _pending.empty())) {
				read = std::move(_reads.front());
				_reads.pop_front();
				const auto i = _pendingByPeer.find({ read->accountId, read->userId });
				if (i != _pendingByPeer.end()) {
					pending = i->second.rbegin()->second.back();
				}
				lastWasRead = true;
			} else {
				const auto count = std::min<std::size_t>(_pending.size(), 128);
				batch.assign(_pending.begin(), _pending.begin() + count);
				lastWasRead = false;
			}
		}
		if (read && (read->accountId <= 0 || read->userId <= 0)) {
			read->callback({ {}, "Invalid account or user ID" });
			continue;
		}
		auto error = std::string();
		if (!db) {
			if (sqlite3_open_v2(_path.c_str(), &db,
					SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
				error = db ? sqlite3_errmsg(db) : "sqlite open failed";
				sqlite3_close(db);
				db = nullptr;
			} else {
				sqlite3_busy_timeout(db, 1000);
				if (!Initialize(db, error)) {
					sqlite3_close(db);
					db = nullptr;
				}
			}
		}
		if (read) {
			const auto fromPending = pending.has_value();
			auto result = db
				? ReadLatest(db, read->accountId, read->userId, std::move(pending))
				: ExactPresenceReadResult{ std::move(pending), std::move(error), fromPending };
			read->callback(std::move(result));
			continue;
		}
		if (db && Write(db, batch, error)) {
			const auto lock = std::lock_guard(_mutex);
			for (const auto &item : batch) {
				const auto peer = _pendingByPeer.find({ item.accountId, item.userId });
				const auto timestamp = peer->second.find(item.observedAt);
				timestamp->second.pop_front();
				if (timestamp->second.empty()) peer->second.erase(timestamp);
				if (peer->second.empty()) _pendingByPeer.erase(peer);
			}
			_pending.erase(_pending.begin(), _pending.begin() + batch.size());
			continue;
		}
		if (db) {
			sqlite3_close(db);
			db = nullptr;
		}
		if (_error) _error(error);
		auto lock = std::unique_lock(_mutex);
		if (_stopping) {
			if (!_reads.empty()) continue;
			lock.unlock();
			if (_error) _error("Exact presence observations remain unsaved at shutdown");
			break;
		}
		_wake.wait_for(lock, std::chrono::seconds(2), [this] { return _stopping || !_reads.empty(); });
	}
	if (db) sqlite3_close(db);
}

} // namespace TeleForge::Spy
