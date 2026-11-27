#include "tfc/features/sync/teleforge_cloud_outbox.h"

#include "tfc/libs/sqlite/sqlite3.h"

#include <algorithm>
#include <cstdio>
#ifdef _WIN32
#include <filesystem>
#endif
#include <stdexcept>
#include <utility>

namespace TeleForge::Cloud {
namespace {

[[noreturn]] void Fail(sqlite3 *db, const char *action) {
	throw std::runtime_error(std::string(action) + ": " + sqlite3_errmsg(db));
}

void Exec(sqlite3 *db, const char *sql) {
	if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
		Fail(db, "outbox SQL");
	}
}

class Statement final {
public:
	Statement(sqlite3 *db, const char *sql) : _db(db) {
		if (sqlite3_prepare_v2(db, sql, -1, &_stmt, nullptr) != SQLITE_OK) {
			Fail(db, "outbox prepare");
		}
	}
	~Statement() { sqlite3_finalize(_stmt); }
	sqlite3_stmt *get() const { return _stmt; }
	int step() {
		const auto result = sqlite3_step(_stmt);
		if (result != SQLITE_ROW && result != SQLITE_DONE) {
			Fail(_db, "outbox step");
		}
		return result;
	}
	void text(int index, const std::string &value) {
		if (sqlite3_bind_text(_stmt, index, value.data(), int(value.size()), SQLITE_TRANSIENT) != SQLITE_OK) {
			Fail(_db, "outbox bind");
		}
	}
private:
	sqlite3 *_db;
	sqlite3_stmt *_stmt = nullptr;
};

class Transaction final {
public:
	explicit Transaction(sqlite3 *db) : _db(db) { Exec(db, "BEGIN IMMEDIATE"); }
	~Transaction() { if (_db) sqlite3_exec(_db, "ROLLBACK", nullptr, nullptr, nullptr); }
	void commit() { Exec(_db, "COMMIT"); _db = nullptr; }
private:
	sqlite3 *_db;
};

int Scalar(sqlite3 *db, const char *sql) {
	Statement statement(db, sql);
	if (statement.step() != SQLITE_ROW) throw std::runtime_error("missing outbox pragma");
	return sqlite3_column_int(statement.get(), 0);
}

bool ValidId(const std::string &id) {
	if (id.size() != 36 || id[14] != '4' || (id[19] != '8' && id[19] != '9' && id[19] != 'a' && id[19] != 'b')) return false;
	for (auto i = 0; i != 36; ++i) {
		const auto c = id[i];
		if (i == 8 || i == 13 || i == 18 || i == 23) {
			if (c != '-') return false;
		} else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
			return false;
		}
	}
	return true;
}

sqlite3 *Connect(const std::string &path) {
	sqlite3 *db = nullptr;
	if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
		const auto message = std::string(db ? sqlite3_errmsg(db) : "allocation failed");
		if (db) sqlite3_close(db);
		throw std::runtime_error("outbox open: " + message);
	}
	sqlite3_extended_result_codes(db, 1);
	sqlite3_busy_timeout(db, 1000);
	return db;
}

void Configure(sqlite3 *db) {
	Statement journal(db, "PRAGMA journal_mode");
	if (journal.step() != SQLITE_ROW) throw std::runtime_error("missing outbox journal mode");
	const auto text = reinterpret_cast<const char*>(sqlite3_column_text(journal.get(), 0));
	const auto mode = std::string(text ? text : "");
	if (mode != "delete" && mode != "truncate" && mode != "persist" && mode != "wal") {
		throw std::runtime_error("outbox requires a durable journal mode");
	}
	Exec(db, "PRAGMA synchronous=FULL");
	if (Scalar(db, "PRAGMA synchronous") != 2) throw std::runtime_error("outbox requires synchronous FULL");
}

} // namespace

Outbox::Outbox(sqlite3 *db) : _db(db) {
}
Outbox::Outbox(Outbox &&other) noexcept : _db(std::exchange(other._db, nullptr)) {
}
Outbox &Outbox::operator=(Outbox &&other) noexcept {
	if (this != &other) {
		if (_db) sqlite3_close(_db);
		_db = std::exchange(other._db, nullptr);
	}
	return *this;
}
Outbox::~Outbox() { if (_db) sqlite3_close(_db); }

Outbox Outbox::Create(const std::string &path) {
	// Exclusive creation prevents accidental initialization of an existing DB.
#ifdef _WIN32
	auto file = _wfopen(std::filesystem::u8path(path).c_str(), L"wbx");
#else
	auto file = std::fopen(path.c_str(), "wbx");
#endif
	if (!file) throw std::runtime_error("outbox path already exists or cannot be created");
	if (std::fclose(file) != 0) throw std::runtime_error("outbox file close failed");
	auto result = Outbox(Connect(path));
	Configure(result._db);
	Transaction tx(result._db);
	Exec(result._db, "PRAGMA application_id=1413890882; PRAGMA user_version=2;"
		"CREATE TABLE outbox (id TEXT NOT NULL UNIQUE, version INTEGER NOT NULL, ciphertext BLOB NOT NULL, acknowledged INTEGER NOT NULL DEFAULT 0);"
		"CREATE INDEX outbox_pending ON outbox(acknowledged) WHERE acknowledged=0");
	tx.commit();
	return result;
}

Outbox Outbox::Open(const std::string &path) {
	auto result = Outbox(Connect(path));
	Configure(result._db);
	Transaction tx(result._db);
	const auto version = Scalar(result._db, "PRAGMA user_version");
	if (Scalar(result._db, "PRAGMA application_id") != 1413890882
		|| (version != 1 && version != 2)) {
		throw std::runtime_error("not a supported outbox database");
	}
	if (version == 1) {
		Exec(result._db, "ALTER TABLE outbox ADD COLUMN acknowledged INTEGER NOT NULL DEFAULT 0; PRAGMA user_version=2");
	}
	Exec(result._db, "CREATE INDEX IF NOT EXISTS outbox_pending ON outbox(acknowledged) WHERE acknowledged=0");
	tx.commit();
	return result;
}

std::string Outbox::NewId() {
	unsigned char bytes[16];
	sqlite3_randomness(sizeof(bytes), bytes);
	bytes[6] = (bytes[6] & 0x0f) | 0x40;
	bytes[8] = (bytes[8] & 0x3f) | 0x80;
	const char *hex = "0123456789abcdef";
	std::string result;
	for (auto i = 0; i != 16; ++i) {
		if (i == 4 || i == 6 || i == 8 || i == 10) result += '-';
		result += hex[bytes[i] >> 4];
		result += hex[bytes[i] & 15];
	}
	return result;
}

void Outbox::enqueue(const OutboxEntry &entry) {
	if (!ValidId(entry.id)) {
		throw std::invalid_argument("invalid outbox entry: id");
	}
	if (entry.version <= 0) {
		throw std::invalid_argument("invalid outbox entry: version");
	}
	if (entry.ciphertext.empty()) {
		throw std::invalid_argument("invalid outbox entry: empty ciphertext");
	}
	if (entry.ciphertext.size() > 2147483647U) {
		throw std::invalid_argument("invalid outbox entry: ciphertext too large");
	}
	Transaction tx(_db);
	Statement insert(_db, "INSERT INTO outbox(id,version,ciphertext) VALUES(?,?,?) ON CONFLICT(id) DO NOTHING");
	insert.text(1, entry.id);
	if (sqlite3_bind_int(insert.get(), 2, entry.version) != SQLITE_OK
		|| sqlite3_bind_blob(insert.get(), 3, entry.ciphertext.data(), int(entry.ciphertext.size()), SQLITE_TRANSIENT) != SQLITE_OK) Fail(_db, "outbox bind");
	insert.step();
	Statement check(_db, "SELECT version,ciphertext,acknowledged FROM outbox WHERE id=?");
	check.text(1, entry.id);
	if (check.step() != SQLITE_ROW
		|| sqlite3_column_int(check.get(), 2) != 0
		|| sqlite3_column_int(check.get(), 0) != entry.version
		|| sqlite3_column_bytes(check.get(), 1) != int(entry.ciphertext.size())) {
		throw std::runtime_error("outbox ID conflict");
	}
	const auto data = static_cast<const unsigned char*>(sqlite3_column_blob(check.get(), 1));
	if (!data || !std::equal(entry.ciphertext.begin(), entry.ciphertext.end(), data)) throw std::runtime_error("outbox ID conflict");
	tx.commit();
}

std::vector<OutboxEntry> Outbox::pending(int limit) {
	if (limit <= 0) throw std::invalid_argument("invalid outbox limit");
	Statement query(_db, "SELECT id,version,ciphertext FROM outbox WHERE acknowledged=0 ORDER BY rowid LIMIT ?");
	if (sqlite3_bind_int(query.get(), 1, limit) != SQLITE_OK) Fail(_db, "outbox bind");
	std::vector<OutboxEntry> result;
	while (query.step() == SQLITE_ROW) {
		const auto id = reinterpret_cast<const char*>(sqlite3_column_text(query.get(), 0));
		const auto bytes = static_cast<const unsigned char*>(sqlite3_column_blob(query.get(), 2));
		const auto size = sqlite3_column_bytes(query.get(), 2);
		if (!id || !bytes || size <= 0) throw std::runtime_error("invalid outbox row");
		result.push_back({ id, sqlite3_column_int(query.get(), 1), { bytes, bytes + size } });
	}
	return result;
}

bool Outbox::contains(const std::string &id) {
	Statement query(_db, "SELECT 1 FROM outbox WHERE id=?");
	query.text(1, id);
	return query.step() == SQLITE_ROW;
}

void Outbox::ack(const std::string &id) {
	if (!ValidId(id)) throw std::invalid_argument("invalid outbox ID");
	Transaction tx(_db);
	Statement statement(_db, "UPDATE outbox SET acknowledged=1, version=0, ciphertext=x'00' WHERE id=? AND acknowledged=0");
	statement.text(1, id);
	statement.step();
	tx.commit();
}

} // namespace TeleForge::Cloud
