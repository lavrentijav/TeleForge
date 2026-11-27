#include "libpq-fe.h"
#include "tfc/features/sync/teleforge_archive_pg.h"

#include <cassert>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

using Row = std::vector<std::string>;
struct pg_result { ExecStatusType status; std::vector<Row> rows; };
struct pg_conn {
	PGTransactionStatusType state = PQTRANS_IDLE;
	std::map<std::string, Row> rows, snapshot, backup;
	int rollbacks = 0;
};
ConnStatusType PQstatus(const PGconn *) { return CONNECTION_OK; }
PGTransactionStatusType PQtransactionStatus(const PGconn *c) { return c->state; }
PGresult *PQexec(PGconn *c, const char *sql) {
	const auto s = std::string(sql);
	if (s.find("BEGIN") == 0) { c->state = PQTRANS_INTRANS; c->backup = c->rows; c->snapshot = c->rows; }
	if (s == "COMMIT") c->state = PQTRANS_IDLE;
	if (s == "ROLLBACK") { c->rows = c->backup; c->state = PQTRANS_IDLE; ++c->rollbacks; }
	return new pg_result{ PGRES_COMMAND_OK, {} };
}
PGresult *PQexecParams(PGconn *c, const char *sql, int count, const unsigned int *,
		const char *const *v, const int *lengths, const int *formats, int binary) {
	const auto s = std::string(sql);
	assert(c->state == PQTRANS_INTRANS);
	if (s.find("INSERT") == 0) {
		assert(count == 4 && formats[3] == 1);
		c->rows.emplace(std::string(v[0]) + v[1], Row{v[1], v[2], std::string(v[3], lengths[3])});
		return new pg_result{PGRES_COMMAND_OK, {}};
	}
	if (s.find("SELECT 1") == 0) {
		const auto i = c->rows.find(std::string(v[0]) + v[1]);
		const auto equal = i != c->rows.end() && i->second[1] == v[2]
			&& i->second[2] == std::string(v[3], lengths[3]);
		return new pg_result{PGRES_TUPLES_OK, equal ? std::vector<Row>{{"1"}} : std::vector<Row>{}};
	}
	assert(s.find("SELECT event_id") == 0 && count == 3 && binary == 1);
	auto result = new pg_result{PGRES_TUPLES_OK, {}};
	for (const auto &pair : c->snapshot) {
		if (pair.first.substr(0, 64) == v[0] && pair.second[0] > v[1]
			&& int(result->rows.size()) < std::stoi(v[2])) result->rows.push_back(pair.second);
	}
	return result;
}
ExecStatusType PQresultStatus(const PGresult *r) { return r->status; }
void PQclear(PGresult *r) { delete r; }
int PQntuples(const PGresult *r) { return int(r->rows.size()); }
int PQgetisnull(const PGresult *, int, int) { return 0; }
char *PQgetvalue(const PGresult *r, int row, int col) { return const_cast<char*>(r->rows[row][col].data()); }
int PQgetlength(const PGresult *r, int row, int col) { return int(r->rows[row][col].size()); }

template <typename F> void Throws(F f) {
	bool threw = false;
	try { f(); } catch (const std::exception &) { threw = true; }
	assert(threw);
}
int main() {
	using namespace TeleForge::Cloud;
	pg_conn db;
	ArchivePg repo(&db);
	const auto a = std::string(64, 'a'), b = std::string(64, 'b');
	OutboxEntry first{"00000000-0000-4000-8000-000000000001", 1, {0, 1, 255}};
	OutboxEntry second{"00000000-0000-4000-8000-000000000002", 1, {3}};
	repo.ensureSchema();
	repo.insert(a, first);
	repo.insert(a, first);
	repo.insert(b, first);
	auto conflict = first;
	conflict.ciphertext[0] = 2;
	Throws([&] { repo.insert(a, conflict); });
	conflict = first; ++conflict.version;
	Throws([&] { repo.insert(a, conflict); });
	assert(db.rollbacks == 2);
	Throws([&] { repo.insert("bad", first); });
	repo.beginRecovery(a);
	Throws([&] { repo.nextRecoveryPage(0); });
	Throws([&] { repo.insert(a, second); });
	auto page = repo.nextRecoveryPage(1);
	assert(page.size() == 1 && page[0].ciphertext == first.ciphertext);
	// Simulate a concurrent commit after the snapshot was taken.
	db.rows.emplace(a + second.id, Row{second.id, "1", std::string(1, '\3')});
	assert(repo.nextRecoveryPage(1).empty());
	repo.endRecovery();
	repo.beginRecovery(a);
	page = repo.nextRecoveryPage(8);
	assert(page.size() == 2 && page[1].id == second.id);
	repo.endRecovery();
	{ ArchivePg abandoned(&db); abandoned.beginRecovery(b); }
	assert(db.state == PQTRANS_IDLE && db.rollbacks == 3);
}
