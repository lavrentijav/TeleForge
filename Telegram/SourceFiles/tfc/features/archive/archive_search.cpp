#include "tfc/features/archive/archive_search.h"

#include "tfc/features/archive/archive_text_normalize.h"
#include "tfc/libs/sqlite/sqlite3.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <stdexcept>
#include <tuple>

namespace TeleForge::Archive {
namespace {

constexpr auto kMaxLimit = 1000;
constexpr auto kPool = 100;          // Candidates taken from each side before fusion.
constexpr auto kRrfK = 60.;          // Standard reciprocal rank fusion constant.
constexpr auto kMinSimilarity = 0.3; // Below this a vector is not a meaning match.

[[noreturn]] void Fail(sqlite3 *db, const char *what) {
	throw std::runtime_error(std::string("archive search: ") + what
		+ (db ? std::string(" (") + sqlite3_errmsg(db) + ")" : std::string()));
}

class Statement final {
public:
	Statement(sqlite3 *db, const std::string &sql) : _db(db) {
		if (sqlite3_prepare_v2(db, sql.c_str(), -1, &_s, nullptr) != SQLITE_OK) Fail(db, "prepare failed");
	}
	~Statement() { sqlite3_finalize(_s); }
	Statement(const Statement &) = delete;
	Statement &operator=(const Statement &) = delete;

	void bind(int i, std::int64_t value) {
		if (sqlite3_bind_int64(_s, i, value) != SQLITE_OK) Fail(_db, "bind failed");
	}
	void bind(int i, std::string_view value) {
		if (sqlite3_bind_text(_s, i, value.data(), int(value.size()), SQLITE_TRANSIENT) != SQLITE_OK) {
			Fail(_db, "bind failed");
		}
	}
	bool step() {
		const auto result = sqlite3_step(_s);
		if (result == SQLITE_ROW) return true;
		if (result != SQLITE_DONE) Fail(_db, "step failed");
		return false;
	}
	sqlite3_stmt *get() const { return _s; }

private:
	sqlite3 *_db;
	sqlite3_stmt *_s = nullptr;
};

void Exec(sqlite3 *db, const char *sql) {
	if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) Fail(db, "statement failed");
}

class Transaction final {
public:
	explicit Transaction(sqlite3 *db) : _db(db) { Exec(db, "BEGIN IMMEDIATE"); }
	~Transaction() { if (_db) sqlite3_exec(_db, "ROLLBACK", nullptr, nullptr, nullptr); }
	void commit() { Exec(_db, "COMMIT"); _db = nullptr; }
private:
	sqlite3 *_db;
};

std::string ColumnText(sqlite3_stmt *s, int column) {
	const auto data = reinterpret_cast<const char*>(sqlite3_column_text(s, column));
	return data ? std::string(data, std::size_t(sqlite3_column_bytes(s, column))) : std::string();
}

} // namespace

SearchIndex::SearchIndex(std::string path) {
	if (sqlite3_open_v2(path.c_str(), &_db,
			SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
		const auto db = _db;
		_db = nullptr;
		try { Fail(db, "cannot open the index"); } catch (...) { sqlite3_close(db); throw; }
	}
	try {
		sqlite3_busy_timeout(_db, 5000);
		Exec(_db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL");
		Exec(_db,
			"CREATE TABLE IF NOT EXISTS docs ("
			"id INTEGER PRIMARY KEY, account INTEGER NOT NULL, kind INTEGER NOT NULL,"
			"dialog INTEGER NOT NULL, from_id INTEGER NOT NULL, message INTEGER NOT NULL,"
			"date INTEGER NOT NULL, text TEXT NOT NULL,"
			"UNIQUE (account, kind, dialog, message, date));"
			"CREATE INDEX IF NOT EXISTS docs_by_date ON docs (account, date);"
			"CREATE INDEX IF NOT EXISTS docs_by_dialog ON docs (account, dialog, date);"
			"CREATE INDEX IF NOT EXISTS docs_by_message ON docs (account, kind, dialog, message);"
			"CREATE TABLE IF NOT EXISTS state (key TEXT PRIMARY KEY, value INTEGER NOT NULL);"
			"CREATE TABLE IF NOT EXISTS vec (doc_id INTEGER PRIMARY KEY, model TEXT NOT NULL,"
			"dim INTEGER NOT NULL, v BLOB NOT NULL)");
		// FTS5 may be missing in a build; this is where that becomes a clear error.
		Exec(_db, "CREATE VIRTUAL TABLE IF NOT EXISTS docs_fts USING fts5(stems, tokenize='unicode61')");
	} catch (...) {
		sqlite3_close(_db);
		_db = nullptr;
		throw;
	}
}

SearchIndex::~SearchIndex() {
	if (_db) sqlite3_close(_db);
}

bool SearchIndex::add(const SearchDoc &doc) {
	if (!doc.accountId) throw std::invalid_argument("archive search: missing account");
	const auto stems = Text::NormalizeForIndex(doc.text);
	if (stems.empty()) return false;
	Transaction tx(_db);
	std::int64_t id = 0;
	{
		Statement find(_db, "SELECT id FROM docs WHERE account=?1 AND kind=?2 AND dialog=?3 AND message=?4 AND date=?5");
		find.bind(1, doc.accountId); find.bind(2, std::int64_t(doc.kind)); find.bind(3, doc.dialogId);
		find.bind(4, doc.messageId); find.bind(5, doc.date);
		if (find.step()) id = sqlite3_column_int64(find.get(), 0);
	}
	if (id) {
		Statement update(_db, "UPDATE docs SET from_id=?2, text=?3 WHERE id=?1");
		update.bind(1, id); update.bind(2, doc.fromId); update.bind(3, doc.text);
		update.step();
		Statement drop(_db, "DELETE FROM docs_fts WHERE rowid=?1");
		drop.bind(1, id);
		drop.step();
		Statement stale(_db, "DELETE FROM vec WHERE doc_id=?1");
		stale.bind(1, id);
		stale.step();
	} else {
		Statement insert(_db, "INSERT INTO docs (account,kind,dialog,from_id,message,date,text) VALUES (?1,?2,?3,?4,?5,?6,?7)");
		insert.bind(1, doc.accountId); insert.bind(2, std::int64_t(doc.kind)); insert.bind(3, doc.dialogId);
		insert.bind(4, doc.fromId); insert.bind(5, doc.messageId); insert.bind(6, doc.date);
		insert.bind(7, doc.text);
		insert.step();
		id = sqlite3_last_insert_rowid(_db);
	}
	Statement index(_db, "INSERT INTO docs_fts (rowid, stems) VALUES (?1, ?2)");
	index.bind(1, id); index.bind(2, stems);
	index.step();
	tx.commit();
	return true;
}

int SearchIndex::remove(std::int64_t accountId, DocKind kind, std::int64_t dialogId, std::int64_t messageId) {
	Transaction tx(_db);
	{
		Statement drop(_db,
			"DELETE FROM docs_fts WHERE rowid IN (SELECT id FROM docs "
			"WHERE account=?1 AND kind=?2 AND dialog=?3 AND message=?4)");
		drop.bind(1, accountId); drop.bind(2, std::int64_t(kind)); drop.bind(3, dialogId); drop.bind(4, messageId);
		drop.step();
	}
	{
		Statement drop(_db,
			"DELETE FROM vec WHERE doc_id IN (SELECT id FROM docs "
			"WHERE account=?1 AND kind=?2 AND dialog=?3 AND message=?4)");
		drop.bind(1, accountId); drop.bind(2, std::int64_t(kind)); drop.bind(3, dialogId); drop.bind(4, messageId);
		drop.step();
	}
	int removed = 0;
	{
		Statement drop(_db, "DELETE FROM docs WHERE account=?1 AND kind=?2 AND dialog=?3 AND message=?4");
		drop.bind(1, accountId); drop.bind(2, std::int64_t(kind)); drop.bind(3, dialogId); drop.bind(4, messageId);
		drop.step();
		removed = sqlite3_changes(_db);
	}
	tx.commit();
	return removed;
}

std::int64_t SearchIndex::count(std::int64_t accountId) const {
	Statement query(_db, "SELECT count(*) FROM docs WHERE account=?1");
	query.bind(1, accountId);
	return query.step() ? sqlite3_column_int64(query.get(), 0) : 0;
}

std::int64_t SearchIndex::state(const std::string &key) const {
	Statement query(_db, "SELECT value FROM state WHERE key=?1");
	query.bind(1, key);
	return query.step() ? sqlite3_column_int64(query.get(), 0) : 0;
}

void SearchIndex::setState(const std::string &key, std::int64_t value) {
	Statement write(_db, "INSERT INTO state (key, value) VALUES (?1, ?2) "
		"ON CONFLICT(key) DO UPDATE SET value=excluded.value");
	write.bind(1, key); write.bind(2, value);
	write.step();
}

std::vector<SearchHit> SearchIndex::search(
		std::string_view query,
		const SearchFilter &filter,
		int limit,
		int offset) const {
	if (!filter.accountId) throw std::invalid_argument("archive search: missing account");
	if (limit < 1) return {};
	if (limit > kMaxLimit) limit = kMaxLimit;
	if (offset < 0) offset = 0;
	const auto match = Text::FtsQuery(query);
	const auto ranked = !match.empty();
	auto sql = std::string(ranked
		? "SELECT d.kind,d.dialog,d.from_id,d.message,d.date,d.text,bm25(docs_fts) "
			"FROM docs_fts JOIN docs d ON d.id = docs_fts.rowid WHERE docs_fts MATCH ?1 AND d.account=?2"
		: "SELECT d.kind,d.dialog,d.from_id,d.message,d.date,d.text,0.0 "
			"FROM docs d WHERE ?1 = ?1 AND d.account=?2");
	if (filter.dialogId) sql += " AND d.dialog=?3";
	if (filter.fromId) sql += " AND d.from_id=?4";
	if (filter.dateFrom) sql += " AND d.date>=?5";
	if (filter.dateTo) sql += " AND d.date<=?6";
	if (!filter.kinds.empty()) {
		sql += " AND d.kind IN (";
		for (auto i = std::size_t(0); i != filter.kinds.size(); ++i) {
			sql += (i ? "," : "") + std::to_string(int(filter.kinds[i]));
		}
		sql += ")";
	}
	sql += ranked
		? " ORDER BY bm25(docs_fts), d.date DESC, d.id DESC"
		: " ORDER BY d.date DESC, d.id DESC";
	sql += " LIMIT ?7 OFFSET ?8";
	Statement statement(_db, sql);
	statement.bind(1, ranked ? std::string_view(match) : std::string_view("x"));
	statement.bind(2, filter.accountId);
	if (filter.dialogId) statement.bind(3, *filter.dialogId);
	if (filter.fromId) statement.bind(4, *filter.fromId);
	if (filter.dateFrom) statement.bind(5, *filter.dateFrom);
	if (filter.dateTo) statement.bind(6, *filter.dateTo);
	statement.bind(7, std::int64_t(limit));
	statement.bind(8, std::int64_t(offset));
	std::vector<SearchHit> hits;
	while (statement.step()) {
		const auto s = statement.get();
		SearchHit hit;
		hit.kind = DocKind(sqlite3_column_int(s, 0));
		hit.dialogId = sqlite3_column_int64(s, 1);
		hit.fromId = sqlite3_column_int64(s, 2);
		hit.messageId = sqlite3_column_int64(s, 3);
		hit.date = sqlite3_column_int64(s, 4);
		hit.text = ColumnText(s, 5);
		hit.score = sqlite3_column_double(s, 6);
		hits.push_back(std::move(hit));
	}
	return hits;
}

std::vector<VectorWork> SearchIndex::docsWithoutVector(const std::string &model, int limit) const {
	if (limit < 1) return {};
	Statement query(_db,
		"SELECT d.id, d.text FROM docs d LEFT JOIN vec v ON v.doc_id = d.id AND v.model = ?1 "
		"WHERE v.doc_id IS NULL ORDER BY d.id LIMIT ?2");
	query.bind(1, model); query.bind(2, std::int64_t(std::min(limit, kMaxLimit)));
	std::vector<VectorWork> work;
	while (query.step()) {
		work.push_back({ sqlite3_column_int64(query.get(), 0), ColumnText(query.get(), 1) });
	}
	return work;
}

namespace {

// Unit length, or empty when the vector cannot be used.
std::vector<float> Normalized(const std::vector<float> &values) {
	if (values.empty()) return {};
	auto sum = 0.;
	for (const auto value : values) {
		if (!std::isfinite(value)) return {};
		sum += double(value) * double(value);
	}
	if (sum <= 0.) return {};
	const auto scale = 1. / std::sqrt(sum);
	auto result = std::vector<float>(values.size());
	for (auto i = std::size_t(0); i != values.size(); ++i) result[i] = float(double(values[i]) * scale);
	return result;
}

} // namespace

bool SearchIndex::setVector(std::int64_t docId, const std::string &model, const std::vector<float> &values) {
	const auto unit = Normalized(values);
	if (unit.empty() || model.empty()) {
		Statement clear(_db, "DELETE FROM vec WHERE doc_id=?1");
		clear.bind(1, docId);
		clear.step();
		return false;
	}
	Statement write(_db, "INSERT OR REPLACE INTO vec (doc_id, model, dim, v) "
		"SELECT id, ?2, ?3, ?4 FROM docs WHERE id=?1");
	write.bind(1, docId); write.bind(2, model); write.bind(3, std::int64_t(unit.size()));
	if (sqlite3_bind_blob(write.get(), 4, unit.data(), int(unit.size() * sizeof(float)), SQLITE_TRANSIENT) != SQLITE_OK) {
		Fail(_db, "bind failed");
	}
	write.step();
	return sqlite3_changes(_db) == 1;
}

std::vector<SearchHit> SearchIndex::searchHybrid(
		std::string_view query,
		const std::vector<float> &queryVector,
		const std::string &model,
		const SearchFilter &filter,
		int limit) const {
	if (!filter.accountId) throw std::invalid_argument("archive search: missing account");
	if (limit < 1) return {};
	if (limit > kMaxLimit) limit = kMaxLimit;
	const auto unit = Normalized(queryVector);
	if (unit.empty() || model.empty()) {
		return search(query, filter, limit);
	}

	using Key = std::tuple<int, std::int64_t, std::int64_t, std::int64_t>;  // kind, dialog, message, date
	struct Candidate { SearchHit hit; double fused = 0.; };
	auto candidates = std::map<Key, Candidate>();
	const auto add = [&](const SearchHit &hit, int rank) {
		auto &entry = candidates[Key(int(hit.kind), hit.dialogId, hit.messageId, hit.date)];
		if (entry.fused == 0.) entry.hit = hit;
		entry.fused += 1. / (kRrfK + rank);
	};

	if (!Text::FtsQuery(query).empty()) {
		auto rank = 0;
		for (const auto &hit : search(query, filter, kPool)) add(hit, ++rank);
	}

	auto sql = std::string(
		"SELECT d.kind,d.dialog,d.from_id,d.message,d.date,d.text,v.v "
		"FROM vec v JOIN docs d ON d.id = v.doc_id WHERE v.model=?1 AND v.dim=?2 AND d.account=?3");
	if (filter.dialogId) sql += " AND d.dialog=?4";
	if (filter.fromId) sql += " AND d.from_id=?5";
	if (filter.dateFrom) sql += " AND d.date>=?6";
	if (filter.dateTo) sql += " AND d.date<=?7";
	if (!filter.kinds.empty()) {
		sql += " AND d.kind IN (";
		for (auto i = std::size_t(0); i != filter.kinds.size(); ++i) {
			sql += (i ? "," : "") + std::to_string(int(filter.kinds[i]));
		}
		sql += ")";
	}
	Statement scan(_db, sql);
	scan.bind(1, model); scan.bind(2, std::int64_t(unit.size())); scan.bind(3, filter.accountId);
	if (filter.dialogId) scan.bind(4, *filter.dialogId);
	if (filter.fromId) scan.bind(5, *filter.fromId);
	if (filter.dateFrom) scan.bind(6, *filter.dateFrom);
	if (filter.dateTo) scan.bind(7, *filter.dateTo);
	auto similar = std::vector<std::pair<double, SearchHit>>();
	while (scan.step()) {
		const auto s = scan.get();
		if (std::size_t(sqlite3_column_bytes(s, 6)) != unit.size() * sizeof(float)) continue;
		auto stored = std::vector<float>(unit.size());
		std::memcpy(stored.data(), sqlite3_column_blob(s, 6), unit.size() * sizeof(float));
		auto dot = 0.;
		for (auto i = std::size_t(0); i != unit.size(); ++i) dot += double(stored[i]) * double(unit[i]);
		if (dot < kMinSimilarity) continue;
		SearchHit hit;
		hit.kind = DocKind(sqlite3_column_int(s, 0));
		hit.dialogId = sqlite3_column_int64(s, 1);
		hit.fromId = sqlite3_column_int64(s, 2);
		hit.messageId = sqlite3_column_int64(s, 3);
		hit.date = sqlite3_column_int64(s, 4);
		hit.text = ColumnText(s, 5);
		similar.emplace_back(dot, std::move(hit));
	}
	std::stable_sort(similar.begin(), similar.end(), [](const auto &a, const auto &b) {
		return a.first != b.first ? a.first > b.first : a.second.date > b.second.date;
	});
	if (similar.size() > std::size_t(kPool)) similar.resize(kPool);
	auto rank = 0;
	for (const auto &entry : similar) add(entry.second, ++rank);

	auto merged = std::vector<Candidate>();
	merged.reserve(candidates.size());
	for (auto &entry : candidates) merged.push_back(std::move(entry.second));
	std::stable_sort(merged.begin(), merged.end(), [](const Candidate &a, const Candidate &b) {
		return a.fused != b.fused ? a.fused > b.fused : a.hit.date > b.hit.date;
	});
	if (merged.size() > std::size_t(limit)) merged.resize(limit);
	auto result = std::vector<SearchHit>();
	result.reserve(merged.size());
	for (auto &entry : merged) {
		entry.hit.score = -entry.fused;
		result.push_back(std::move(entry.hit));
	}
	return result;
}

bool ApplyRerankScores(std::vector<SearchHit> &hits, const std::vector<float> &scores) {
	if (scores.empty() || scores.size() > hits.size()) return false;
	for (auto i = std::size_t(0); i != scores.size(); ++i) {
		hits[i].score = -double(scores[i]);
	}
	std::stable_sort(hits.begin(), hits.begin() + std::ptrdiff_t(scores.size()),
		[](const SearchHit &a, const SearchHit &b) { return a.score < b.score; });
	return true;
}

} // namespace TeleForge::Archive
