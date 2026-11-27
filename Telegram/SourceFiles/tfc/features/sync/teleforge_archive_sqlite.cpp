#include "tfc/features/sync/teleforge_archive_sqlite.h"

#include "tfc/libs/sqlite/sqlite3.h"

#include <stdexcept>
#include <utility>

namespace TeleForge::Cloud {
namespace {

constexpr auto kMaxCiphertext = std::size_t(16 * 1024 * 1024 + 4096);
constexpr auto kMaxPage = 8;
constexpr auto kApplicationId = 0x54464131; // "TFA1"
constexpr auto kUserVersion = 1;

[[noreturn]] void Fail(sqlite3 *db, const char *action) {
	throw std::runtime_error(std::string(action) + ": " + sqlite3_errmsg(db));
}

void Exec(sqlite3 *db, const char *sql) {
	if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
		Fail(db, "archive SQL");
	}
}

class Statement final {
public:
	Statement(sqlite3 *db, const char *sql) : _db(db) {
		if (sqlite3_prepare_v2(db, sql, -1, &_stmt, nullptr) != SQLITE_OK) {
			Fail(db, "archive prepare");
		}
	}
	Statement(const Statement &) = delete;
	Statement &operator=(const Statement &) = delete;
	~Statement() { sqlite3_finalize(_stmt); }
	sqlite3_stmt *get() const { return _stmt; }
	int step() {
		const auto result = sqlite3_step(_stmt);
		if (result != SQLITE_ROW && result != SQLITE_DONE) {
			Fail(_db, "archive step");
		}
		return result;
	}
	void text(int index, const std::string &value) {
		if (sqlite3_bind_text(_stmt, index, value.data(), int(value.size()), SQLITE_TRANSIENT) != SQLITE_OK) {
			Fail(_db, "archive bind");
		}
	}
	void integer(int index, int value) {
		if (sqlite3_bind_int(_stmt, index, value) != SQLITE_OK) Fail(_db, "archive bind");
	}
	void blob(int index, const std::vector<unsigned char> &value) {
		if (sqlite3_bind_blob64(_stmt, index, value.data(), value.size(), SQLITE_STATIC) != SQLITE_OK) {
			Fail(_db, "archive bind");
		}
	}
private:
	sqlite3 *_db;
	sqlite3_stmt *_stmt = nullptr;
};

class Transaction final {
public:
	explicit Transaction(sqlite3 *db) : _db(db) { Exec(db, "BEGIN IMMEDIATE"); }
	Transaction(const Transaction &) = delete;
	Transaction &operator=(const Transaction &) = delete;
	~Transaction() { if (_db) sqlite3_exec(_db, "ROLLBACK", nullptr, nullptr, nullptr); }
	void commit() { Exec(_db, "COMMIT"); _db = nullptr; }
private:
	sqlite3 *_db;
};

void Rollback(sqlite3 *db) noexcept {
	if (db) sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
}

int Scalar(sqlite3 *db, const char *sql) {
	Statement statement(db, sql);
	if (statement.step() != SQLITE_ROW) throw std::runtime_error("missing archive pragma");
	return sqlite3_column_int(statement.get(), 0);
}

bool Hex(char c) {
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}
bool ValidTenant(const std::string &tenant) {
	if (tenant.size() != 64) return false;
	for (const auto c : tenant) if (!Hex(c)) return false;
	return true;
}
bool ValidId(const std::string &id) {
	if (id.size() != 36 || id[14] != '4'
		|| (id[19] != '8' && id[19] != '9' && id[19] != 'a' && id[19] != 'b')) return false;
	for (auto i = 0; i != 36; ++i) {
		if (i == 8 || i == 13 || i == 18 || i == 23) {
			if (id[i] != '-') return false;
		} else if (!Hex(id[i])) return false;
	}
	return true;
}

void CheckEntry(const std::string &tenant, const OutboxEntry &entry) {
	if (!ValidTenant(tenant) || !ValidId(entry.id) || entry.version <= 0
		|| entry.ciphertext.empty() || entry.ciphertext.size() > kMaxCiphertext) {
		throw std::invalid_argument("invalid encrypted archive entry");
	}
}

// Must run inside an open transaction. Exact repeats succeed; a different
// version or ciphertext under the same tenant + ID throws.
void InsertOne(sqlite3 *db, const std::string &tenant, const OutboxEntry &entry) {
	{
		Statement insert(db, "INSERT OR IGNORE INTO archive (tenant,id,version,ciphertext) VALUES (?1,?2,?3,?4)");
		insert.text(1, tenant);
		insert.text(2, entry.id);
		insert.integer(3, entry.version);
		insert.blob(4, entry.ciphertext);
		insert.step();
	}
	Statement check(db, "SELECT 1 FROM archive WHERE tenant=?1 AND id=?2 AND version=?3 AND ciphertext=?4");
	check.text(1, tenant);
	check.text(2, entry.id);
	check.integer(3, entry.version);
	check.blob(4, entry.ciphertext);
	if (check.step() != SQLITE_ROW) {
		throw std::runtime_error("conflicting encrypted archive event");
	}
}

} // namespace

ArchiveSqlite::ArchiveSqlite(std::string path) {
	if (sqlite3_open_v2(path.c_str(), &_db,
			SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
		const auto message = std::string(_db ? sqlite3_errmsg(_db) : "allocation failed");
		if (_db) sqlite3_close(_db);
		_db = nullptr;
		throw std::runtime_error("archive open: " + message);
	}
	try {
		sqlite3_extended_result_codes(_db, 1);
		sqlite3_busy_timeout(_db, 5000);
		{
			Statement journal(_db, "PRAGMA journal_mode=WAL");
			if (journal.step() != SQLITE_ROW) throw std::runtime_error("missing archive journal mode");
			const auto text = reinterpret_cast<const char*>(sqlite3_column_text(journal.get(), 0));
			if (std::string(text ? text : "") != "wal") {
				throw std::runtime_error("archive requires WAL journal mode");
			}
		}
		Exec(_db, "PRAGMA synchronous=FULL");
		if (Scalar(_db, "PRAGMA synchronous") != 2) {
			throw std::runtime_error("archive requires synchronous FULL");
		}
		ensureSchema();
	} catch (...) {
		sqlite3_close(_db);
		_db = nullptr;
		throw;
	}
}

ArchiveSqlite::~ArchiveSqlite() {
	cancelRecovery();
	if (_db) sqlite3_close(_db);
}

void ArchiveSqlite::ensureSchema() {
	if (_recovering) throw std::logic_error("archive recovery active");
	Transaction tx(_db);
	const auto id = Scalar(_db, "PRAGMA application_id");
	const auto version = Scalar(_db, "PRAGMA user_version");
	if (id == kApplicationId && version == kUserVersion) {
		tx.commit();
		return;
	}
	// Only a brand-new empty database may be initialized.
	if (id != 0 || version != 0
		|| Scalar(_db, "SELECT count(*) FROM sqlite_master") != 0) {
		throw std::runtime_error("not a TeleForge archive database");
	}
	Exec(_db, "PRAGMA application_id=1413890353; PRAGMA user_version=1;"
		"CREATE TABLE archive (tenant TEXT NOT NULL, id TEXT NOT NULL,"
		"version INTEGER NOT NULL CHECK(version>0), ciphertext BLOB NOT NULL,"
		"PRIMARY KEY(tenant,id)) WITHOUT ROWID");
	tx.commit();
}

void ArchiveSqlite::insert(const std::string &tenant, const OutboxEntry &entry) {
	if (_recovering) throw std::logic_error("archive recovery active");
	CheckEntry(tenant, entry);
	Transaction tx(_db);
	InsertOne(_db, tenant, entry);
	tx.commit();
}

void ArchiveSqlite::insertBatch(const std::string &tenant, const std::vector<OutboxEntry> &entries) {
	if (_recovering) throw std::logic_error("archive recovery active");
	for (const auto &entry : entries) CheckEntry(tenant, entry);
	if (entries.empty()) return;
	Transaction tx(_db);
	for (const auto &entry : entries) InsertOne(_db, tenant, entry);
	tx.commit();
}

void ArchiveSqlite::beginRecovery(const std::string &tenant) {
	if (!ValidTenant(tenant)) throw std::invalid_argument("invalid archive tenant");
	if (_recovering) throw std::logic_error("archive recovery active");
	Exec(_db, "BEGIN");
	try {
		// A deferred transaction only pins its snapshot on the first read.
		Statement pin(_db, "SELECT 1 FROM archive LIMIT 1");
		pin.step();
	} catch (...) {
		Rollback(_db);
		throw;
	}
	_tenant = tenant;
	_after.clear();
	_recovering = true;
	_finished = false;
}

std::vector<OutboxEntry> ArchiveSqlite::nextRecoveryPage(int limit) {
	if (!_recovering || limit < 1 || limit > kMaxPage) {
		throw std::invalid_argument("invalid archive recovery state or limit");
	}
	if (_finished) return {};
	try {
		Statement select(_db, "SELECT id,version,ciphertext FROM archive "
			"WHERE tenant=?1 AND id>?2 ORDER BY id LIMIT ?3");
		select.text(1, _tenant);
		select.text(2, _after);
		select.integer(3, limit);
		std::vector<OutboxEntry> page;
		while (select.step() == SQLITE_ROW) {
			const auto stmt = select.get();
			const auto idText = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
			OutboxEntry entry;
			entry.id.assign(idText ? idText : "", std::size_t(sqlite3_column_bytes(stmt, 0)));
			entry.version = sqlite3_column_int(stmt, 1);
			const auto size = sqlite3_column_bytes(stmt, 2);
			const auto data = static_cast<const unsigned char*>(sqlite3_column_blob(stmt, 2));
			if (!ValidId(entry.id) || entry.id <= _after || entry.version <= 0
				|| size <= 0 || std::size_t(size) > kMaxCiphertext || !data) {
				throw std::runtime_error("invalid archive row");
			}
			entry.ciphertext.assign(data, data + size);
			_after = entry.id;
			page.push_back(std::move(entry));
		}
		_finished = int(page.size()) < limit;
		return page;
	} catch (...) {
		Rollback(_db);
		_recovering = false;
		throw;
	}
}

void ArchiveSqlite::endRecovery() {
	if (!_recovering) throw std::logic_error("archive recovery not active");
	try {
		Exec(_db, "COMMIT");
		_recovering = false;
	} catch (...) {
		Rollback(_db);
		_recovering = false;
		throw;
	}
}

void ArchiveSqlite::cancelRecovery() noexcept {
	if (_recovering) {
		Rollback(_db);
		_recovering = false;
	}
}

} // namespace TeleForge::Cloud
