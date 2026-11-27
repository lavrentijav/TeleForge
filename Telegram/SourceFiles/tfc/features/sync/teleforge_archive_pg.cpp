#include "tfc/features/sync/teleforge_archive_pg.h"

#include <stdexcept>
#include <utility>

#ifdef TELEFORGE_WITH_POSTGRES
#include <libpq-fe.h>
#include <memory>
#endif

namespace TeleForge::Cloud {
#ifdef TELEFORGE_WITH_POSTGRES
namespace {

constexpr auto kMaxCiphertext = 16 * 1024 * 1024 + 4096;
constexpr auto kMaxPage = 8;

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

using Result = std::unique_ptr<PGresult, decltype(&PQclear)>;
Result Exec(PGconn *connection, const char *sql, ExecStatusType expected) {
	Result result(PQexec(connection, sql), &PQclear);
	if (!result || PQresultStatus(result.get()) != expected) {
		throw std::runtime_error("archive PostgreSQL operation failed");
	}
	return result;
}
Result Params(PGconn *connection, const char *sql, int count,
		const char *const *values, const int *lengths, const int *formats,
		ExecStatusType expected, int resultFormat = 0) {
	Result result(PQexecParams(connection, sql, count, nullptr, values, lengths,
		formats, resultFormat), &PQclear);
	if (!result || PQresultStatus(result.get()) != expected) {
		throw std::runtime_error("archive PostgreSQL operation failed");
	}
	return result;
}
void Idle(PGconn *connection) {
	if (!connection || PQstatus(connection) != CONNECTION_OK
		|| PQtransactionStatus(connection) != PQTRANS_IDLE) {
		throw std::runtime_error("archive PostgreSQL connection is not idle");
	}
}
void Rollback(PGconn *connection) noexcept {
	if (connection) {
		if (auto result = PQexec(connection, "ROLLBACK")) PQclear(result);
	}
}
class Transaction final {
public:
	explicit Transaction(PGconn *connection) : _connection(connection) {
		Idle(connection);
		Exec(connection, "BEGIN", PGRES_COMMAND_OK);
	}
	~Transaction() { if (_connection) Rollback(_connection); }
	void commit() {
		Exec(_connection, "COMMIT", PGRES_COMMAND_OK);
		_connection = nullptr;
	}
private:
	PGconn *_connection;
};

} // namespace

ArchivePg::ArchivePg(pg_conn *connection) : _connection(connection) {
	if (!connection) throw std::invalid_argument("missing archive PostgreSQL connection");
}
ArchivePg::~ArchivePg() { cancelRecovery(); }

void ArchivePg::cancelRecovery() noexcept {
	if (_recovering) {
		Rollback(_connection);
		_recovering = false;
	}
}

void ArchivePg::ensureSchema() {
	if (_recovering) throw std::logic_error("archive recovery active");
	Transaction tx(_connection);
	Exec(_connection,
		"CREATE TABLE IF NOT EXISTS teleforge_archive_events_v1 ("
		"tenant_id text COLLATE \"C\" NOT NULL, event_id text COLLATE \"C\" NOT NULL,"
		"version integer NOT NULL CHECK (version > 0), ciphertext bytea NOT NULL,"
		"CHECK (octet_length(ciphertext) BETWEEN 1 AND 16781312),"
		"PRIMARY KEY (tenant_id, event_id))", PGRES_COMMAND_OK);
	tx.commit();
}

namespace {

void CheckEntry(const std::string &tenant, const OutboxEntry &entry) {
	if (!ValidTenant(tenant) || !ValidId(entry.id) || entry.version <= 0
		|| entry.ciphertext.empty() || entry.ciphertext.size() > kMaxCiphertext) {
		throw std::invalid_argument("invalid encrypted archive entry");
	}
}

// Must run inside an open transaction. Exact repeats succeed; a different
// version or ciphertext under the same tenant + ID throws.
void InsertOne(PGconn *connection, const std::string &tenant, const OutboxEntry &entry) {
	const auto version = std::to_string(entry.version);
	const char *values[] = { tenant.c_str(), entry.id.c_str(), version.c_str(),
		reinterpret_cast<const char*>(entry.ciphertext.data()) };
	const int lengths[] = { 0, 0, 0, int(entry.ciphertext.size()) };
	const int formats[] = { 0, 0, 0, 1 };
	Params(connection, "INSERT INTO teleforge_archive_events_v1 "
		"(tenant_id,event_id,version,ciphertext) VALUES ($1,$2,$3::integer,$4::bytea) "
		"ON CONFLICT (tenant_id,event_id) DO NOTHING", 4, values, lengths, formats,
		PGRES_COMMAND_OK);
	const auto result = Params(connection, "SELECT 1 FROM teleforge_archive_events_v1 "
		"WHERE tenant_id=$1 AND event_id=$2 AND version=$3::integer AND ciphertext=$4::bytea",
		4, values, lengths, formats, PGRES_TUPLES_OK);
	if (PQntuples(result.get()) != 1) {
		throw std::runtime_error("conflicting encrypted archive event");
	}
}

} // namespace

void ArchivePg::insert(const std::string &tenant, const OutboxEntry &entry) {
	if (_recovering) throw std::logic_error("archive recovery active");
	CheckEntry(tenant, entry);
	Transaction tx(_connection);
	InsertOne(_connection, tenant, entry);
	tx.commit();
}

void ArchivePg::insertBatch(const std::string &tenant, const std::vector<OutboxEntry> &entries) {
	if (_recovering) throw std::logic_error("archive recovery active");
	for (const auto &entry : entries) CheckEntry(tenant, entry);
	if (entries.empty()) return;
	Transaction tx(_connection);
	for (const auto &entry : entries) InsertOne(_connection, tenant, entry);
	tx.commit();
}

void ArchivePg::beginRecovery(const std::string &tenant) {
	if (!ValidTenant(tenant)) throw std::invalid_argument("invalid archive tenant");
	if (_recovering) throw std::logic_error("archive recovery active");
	Idle(_connection);
	_tenant = tenant;
	_after.clear();
	Exec(_connection, "BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY", PGRES_COMMAND_OK);
	_recovering = true;
	_finished = false;
}

std::vector<OutboxEntry> ArchivePg::nextRecoveryPage(int limit) {
	if (!_recovering || limit < 1 || limit > kMaxPage) {
		throw std::invalid_argument("invalid archive recovery state or limit");
	}
	if (_finished) return {};
	try {
		const auto count = std::to_string(limit);
		const char *values[] = { _tenant.c_str(), _after.c_str(), count.c_str() };
		const auto result = Params(_connection,
			"SELECT event_id,version::text,ciphertext FROM teleforge_archive_events_v1 "
			"WHERE tenant_id=$1 AND event_id > $2 ORDER BY event_id LIMIT $3::integer",
			3, values, nullptr, nullptr, PGRES_TUPLES_OK, 1);
		std::vector<OutboxEntry> page;
		for (auto i = 0; i != PQntuples(result.get()); ++i) {
			if (PQgetisnull(result.get(), i, 0) || PQgetisnull(result.get(), i, 1)
				|| PQgetisnull(result.get(), i, 2)) throw std::runtime_error("invalid archive row");
			OutboxEntry entry;
			entry.id.assign(PQgetvalue(result.get(), i, 0), PQgetlength(result.get(), i, 0));
			const auto version = std::string(PQgetvalue(result.get(), i, 1), PQgetlength(result.get(), i, 1));
			std::size_t consumed = 0;
			entry.version = std::stoi(version, &consumed);
			const auto size = PQgetlength(result.get(), i, 2);
			if (!ValidId(entry.id) || entry.id <= _after || consumed != version.size()
				|| entry.version <= 0 || size <= 0 || size > kMaxCiphertext) {
				throw std::runtime_error("invalid archive row");
			}
			const auto data = reinterpret_cast<const unsigned char*>(PQgetvalue(result.get(), i, 2));
			entry.ciphertext.assign(data, data + size);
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
void ArchivePg::endRecovery() {
	if (!_recovering) throw std::logic_error("archive recovery not active");
	try {
		Exec(_connection, "COMMIT", PGRES_COMMAND_OK);
		_recovering = false;
	} catch (...) {
		Rollback(_connection);
		_recovering = false;
		throw;
	}
}
#else
ArchivePg::ArchivePg(pg_conn *connection) : _connection(connection) {
	throw std::runtime_error("PostgreSQL support not compiled");
}
ArchivePg::~ArchivePg() = default;
void ArchivePg::cancelRecovery() noexcept {}
void ArchivePg::ensureSchema() { throw std::runtime_error("PostgreSQL support not compiled"); }
void ArchivePg::insert(const std::string &, const OutboxEntry &) { throw std::runtime_error("PostgreSQL support not compiled"); }
void ArchivePg::insertBatch(const std::string &, const std::vector<OutboxEntry> &) { throw std::runtime_error("PostgreSQL support not compiled"); }
void ArchivePg::beginRecovery(const std::string &) { throw std::runtime_error("PostgreSQL support not compiled"); }
std::vector<OutboxEntry> ArchivePg::nextRecoveryPage(int) { throw std::runtime_error("PostgreSQL support not compiled"); }
void ArchivePg::endRecovery() { throw std::runtime_error("PostgreSQL support not compiled"); }
#endif
} // namespace TeleForge::Cloud
