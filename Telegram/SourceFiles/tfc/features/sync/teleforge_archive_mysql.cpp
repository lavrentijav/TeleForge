#include "tfc/features/sync/teleforge_archive_mysql.h"

#include <stdexcept>
#include <utility>

#ifdef TELEFORGE_WITH_MYSQL
#include <mysql.h>
#include <cstring>
#include <type_traits>
#endif

namespace TeleForge::Cloud {
#ifdef TELEFORGE_WITH_MYSQL
namespace {

constexpr auto kMaxCiphertext = 16 * 1024 * 1024 + 4096;
constexpr auto kMaxPage = 8;
constexpr auto kIdSize = 36;

using Flag = std::remove_pointer_t<decltype(MYSQL_BIND::is_null)>;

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

[[noreturn]] void Fail(unsigned int code) {
	throw std::runtime_error("archive MySQL operation failed (error "
		+ std::to_string(code) + ")");
}
void Query(MYSQL *connection, const char *sql) {
	if (mysql_real_query(connection, sql, (unsigned long)std::strlen(sql)) != 0) {
		Fail(mysql_errno(connection));
	}
}
void Idle(MYSQL *connection) {
	if (!connection || (connection->server_status & SERVER_STATUS_IN_TRANS)) {
		throw std::runtime_error("archive MySQL connection is not idle");
	}
}
void Rollback(MYSQL *connection) noexcept {
	if (connection) mysql_real_query(connection, "ROLLBACK", 8);
}
class Transaction final {
public:
	explicit Transaction(MYSQL *connection) : _connection(connection) {
		Idle(connection);
		Query(connection, "START TRANSACTION");
	}
	Transaction(const Transaction &) = delete;
	Transaction &operator=(const Transaction &) = delete;
	~Transaction() { if (_connection) Rollback(_connection); }
	void commit() {
		Query(_connection, "COMMIT");
		_connection = nullptr;
	}
private:
	MYSQL *_connection;
};

class Statement final {
public:
	Statement(MYSQL *connection, const char *sql) : _statement(mysql_stmt_init(connection)) {
		if (!_statement) Fail(mysql_errno(connection));
		if (mysql_stmt_prepare(_statement, sql, (unsigned long)std::strlen(sql)) != 0) {
			const auto code = mysql_stmt_errno(_statement);
			mysql_stmt_close(_statement);
			Fail(code);
		}
	}
	Statement(const Statement &) = delete;
	Statement &operator=(const Statement &) = delete;
	~Statement() { mysql_stmt_close(_statement); }

	MYSQL_STMT *get() const { return _statement; }
	void execute(MYSQL_BIND *params) {
		if (mysql_stmt_bind_param(_statement, params) != 0
			|| mysql_stmt_execute(_statement) != 0) {
			Fail(mysql_stmt_errno(_statement));
		}
	}
	void store() {
		if (mysql_stmt_store_result(_statement) != 0) Fail(mysql_stmt_errno(_statement));
	}

private:
	MYSQL_STMT *_statement;
};

void BindString(MYSQL_BIND &bind, unsigned long &length, const std::string &value) {
	std::memset(&bind, 0, sizeof(bind));
	length = (unsigned long)value.size();
	bind.buffer_type = MYSQL_TYPE_STRING;
	bind.buffer = const_cast<char*>(value.data());
	bind.buffer_length = length;
	bind.length = &length;
}

// tenant, id, version, ciphertext: the same parameter order for every statement
// that addresses one entry. Holds pointers into itself, so it never moves.
struct EntryParams {
	EntryParams(const std::string &tenant, const OutboxEntry &entry) : version(entry.version) {
		BindString(bind[0], lengths[0], tenant);
		BindString(bind[1], lengths[1], entry.id);
		std::memset(&bind[2], 0, sizeof(bind[2]));
		bind[2].buffer_type = MYSQL_TYPE_LONG;
		bind[2].buffer = &version;
		std::memset(&bind[3], 0, sizeof(bind[3]));
		lengths[3] = (unsigned long)entry.ciphertext.size();
		bind[3].buffer_type = MYSQL_TYPE_BLOB;
		bind[3].buffer = const_cast<unsigned char*>(entry.ciphertext.data());
		bind[3].buffer_length = lengths[3];
		bind[3].length = &lengths[3];
	}
	EntryParams(const EntryParams &) = delete;
	EntryParams &operator=(const EntryParams &) = delete;

	MYSQL_BIND bind[4];
	unsigned long lengths[4] = {};
	int version;
};

void CheckEntry(const std::string &tenant, const OutboxEntry &entry) {
	if (!ValidTenant(tenant) || !ValidId(entry.id) || entry.version <= 0
		|| entry.ciphertext.empty() || entry.ciphertext.size() > kMaxCiphertext) {
		throw std::invalid_argument("invalid encrypted archive entry");
	}
}

// Must run inside an open transaction. Exact repeats succeed; a different
// version or ciphertext under the same tenant + ID throws. The verifying read
// is a locking (current) read, so it sees rows committed by concurrent writers
// regardless of when the transaction snapshot would have been taken.
void InsertOne(MYSQL *connection, const std::string &tenant, const OutboxEntry &entry) {
	EntryParams params(tenant, entry);
	{
		Statement insert(connection, "INSERT INTO teleforge_archive_events_v1 "
			"(tenant_id,event_id,version,ciphertext) VALUES (?,?,?,?) "
			"ON DUPLICATE KEY UPDATE tenant_id=tenant_id");
		insert.execute(params.bind);
	}
	Statement check(connection, "SELECT 1 FROM teleforge_archive_events_v1 "
		"WHERE tenant_id=? AND event_id=? AND version=? AND ciphertext=? LOCK IN SHARE MODE");
	check.execute(params.bind);
	check.store();
	if (mysql_stmt_num_rows(check.get()) != 1) {
		throw std::runtime_error("conflicting encrypted archive event");
	}
}

} // namespace

ArchiveMysql::ArchiveMysql(st_mysql *connection) : _connection(connection) {
	if (!connection) throw std::invalid_argument("missing archive MySQL connection");
}
ArchiveMysql::~ArchiveMysql() { cancelRecovery(); }

void ArchiveMysql::cancelRecovery() noexcept {
	if (_recovering) {
		Rollback(_connection);
		_recovering = false;
	}
}

void ArchiveMysql::ensureSchema() {
	if (_recovering) throw std::logic_error("archive recovery active");
	Idle(_connection);
	// DDL commits implicitly; there is nothing to wrap in a transaction.
	Query(_connection,
		"CREATE TABLE IF NOT EXISTS teleforge_archive_events_v1 ("
		"tenant_id VARCHAR(64) CHARACTER SET ascii COLLATE ascii_bin NOT NULL,"
		"event_id VARCHAR(36) CHARACTER SET ascii COLLATE ascii_bin NOT NULL,"
		"version INT NOT NULL,"
		"ciphertext LONGBLOB NOT NULL,"
		"PRIMARY KEY (tenant_id, event_id)) ENGINE=InnoDB");
}

void ArchiveMysql::insert(const std::string &tenant, const OutboxEntry &entry) {
	if (_recovering) throw std::logic_error("archive recovery active");
	CheckEntry(tenant, entry);
	Transaction tx(_connection);
	InsertOne(_connection, tenant, entry);
	tx.commit();
}

void ArchiveMysql::insertBatch(const std::string &tenant, const std::vector<OutboxEntry> &entries) {
	if (_recovering) throw std::logic_error("archive recovery active");
	for (const auto &entry : entries) CheckEntry(tenant, entry);
	if (entries.empty()) return;
	Transaction tx(_connection);
	for (const auto &entry : entries) InsertOne(_connection, tenant, entry);
	tx.commit();
}

void ArchiveMysql::beginRecovery(const std::string &tenant) {
	if (!ValidTenant(tenant)) throw std::invalid_argument("invalid archive tenant");
	if (_recovering) throw std::logic_error("archive recovery active");
	Idle(_connection);
	_tenant = tenant;
	_after.clear();
	try {
		// Applies to the next transaction only; the snapshot needs REPEATABLE READ.
		Query(_connection, "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ");
		Query(_connection, "START TRANSACTION WITH CONSISTENT SNAPSHOT");
	} catch (...) {
		Rollback(_connection);
		throw;
	}
	_recovering = true;
	_finished = false;
}

std::vector<OutboxEntry> ArchiveMysql::nextRecoveryPage(int limit) {
	if (!_recovering || limit < 1 || limit > kMaxPage) {
		throw std::invalid_argument("invalid archive recovery state or limit");
	}
	if (_finished) return {};
	try {
		Statement select(_connection,
			"SELECT event_id,version,ciphertext FROM teleforge_archive_events_v1 "
			"WHERE tenant_id=? AND event_id > ? ORDER BY event_id LIMIT ?");
		MYSQL_BIND params[3];
		unsigned long lengths[2] = {};
		BindString(params[0], lengths[0], _tenant);
		BindString(params[1], lengths[1], _after);
		auto count = (long long)limit;
		std::memset(&params[2], 0, sizeof(params[2]));
		params[2].buffer_type = MYSQL_TYPE_LONGLONG;
		params[2].buffer = &count;
		select.execute(params);

		char idBuffer[kIdSize + 1] = {};
		int version = 0;
		unsigned long resultLengths[3] = {};
		Flag nulls[3] = {};
		Flag errors[3] = {};
		MYSQL_BIND result[3];
		std::memset(result, 0, sizeof(result));
		result[0].buffer_type = MYSQL_TYPE_STRING;
		result[0].buffer = idBuffer;
		result[0].buffer_length = sizeof(idBuffer);
		result[1].buffer_type = MYSQL_TYPE_LONG;
		result[1].buffer = &version;
		result[2].buffer_type = MYSQL_TYPE_BLOB; // Sized after the length is known.
		for (auto i = 0; i != 3; ++i) {
			result[i].length = &resultLengths[i];
			result[i].is_null = &nulls[i];
			result[i].error = &errors[i];
		}
		if (mysql_stmt_bind_result(select.get(), result) != 0) {
			Fail(mysql_stmt_errno(select.get()));
		}
		select.store();

		std::vector<OutboxEntry> page;
		while (true) {
			const auto status = mysql_stmt_fetch(select.get());
			if (status == MYSQL_NO_DATA) break;
			if (status != 0 && status != MYSQL_DATA_TRUNCATED) {
				Fail(mysql_stmt_errno(select.get()));
			}
			if (int(page.size()) >= limit || nulls[0] || nulls[1] || nulls[2]
				|| errors[0] || errors[1] || resultLengths[0] != kIdSize) {
				throw std::runtime_error("invalid archive row");
			}
			OutboxEntry entry;
			entry.id.assign(idBuffer, resultLengths[0]);
			entry.version = version;
			const auto size = resultLengths[2];
			if (!ValidId(entry.id) || entry.id <= _after || entry.version <= 0
				|| size == 0 || size > kMaxCiphertext) {
				throw std::runtime_error("invalid archive row");
			}
			entry.ciphertext.resize(size);
			MYSQL_BIND column;
			std::memset(&column, 0, sizeof(column));
			unsigned long columnLength = 0;
			column.buffer_type = MYSQL_TYPE_BLOB;
			column.buffer = entry.ciphertext.data();
			column.buffer_length = size;
			column.length = &columnLength;
			if (mysql_stmt_fetch_column(select.get(), &column, 2, 0) != 0
				|| columnLength != size) {
				throw std::runtime_error("invalid archive row");
			}
			_after = entry.id;
			page.push_back(std::move(entry));
		}
		_finished = int(page.size()) < limit;
		return page;
	} catch (...) {
		Rollback(_connection);
		_recovering = false;
		throw;
	}
}

void ArchiveMysql::endRecovery() {
	if (!_recovering) throw std::logic_error("archive recovery not active");
	try {
		Query(_connection, "COMMIT");
		_recovering = false;
	} catch (...) {
		Rollback(_connection);
		_recovering = false;
		throw;
	}
}
#else
ArchiveMysql::ArchiveMysql(st_mysql *connection) : _connection(connection) {
	throw std::runtime_error("MySQL support not compiled");
}
ArchiveMysql::~ArchiveMysql() = default;
void ArchiveMysql::cancelRecovery() noexcept {}
void ArchiveMysql::ensureSchema() { throw std::runtime_error("MySQL support not compiled"); }
void ArchiveMysql::insert(const std::string &, const OutboxEntry &) { throw std::runtime_error("MySQL support not compiled"); }
void ArchiveMysql::insertBatch(const std::string &, const std::vector<OutboxEntry> &) { throw std::runtime_error("MySQL support not compiled"); }
void ArchiveMysql::beginRecovery(const std::string &) { throw std::runtime_error("MySQL support not compiled"); }
std::vector<OutboxEntry> ArchiveMysql::nextRecoveryPage(int) { throw std::runtime_error("MySQL support not compiled"); }
void ArchiveMysql::endRecovery() { throw std::runtime_error("MySQL support not compiled"); }
#endif
} // namespace TeleForge::Cloud
