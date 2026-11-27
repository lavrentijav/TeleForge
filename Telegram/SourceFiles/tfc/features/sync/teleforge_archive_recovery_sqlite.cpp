#include "tfc/features/sync/teleforge_archive_recovery_sqlite.h"

#include "tfc/features/sync/teleforge_archive_connector.h"

#include "tfc/features/sync/teleforge_archive_recovery_crypto.h"
#include "tfc/features/sync/teleforge_profile_archive.h"
#include "tfc/libs/sqlite/sqlite3.h"

#include <memory>
#include <stdexcept>
#include <utility>

namespace TeleForge::Cloud {
namespace {

namespace fs = std::filesystem;

constexpr auto kSchema = "CREATE TABLE recovered_archive_events("
	"tenant BLOB NOT NULL,event_id BLOB NOT NULL,envelope_version INTEGER NOT NULL,"
	"ciphertext BLOB NOT NULL,event_v2 BLOB NOT NULL,"
	"PRIMARY KEY(tenant,event_id)) WITHOUT ROWID";

void Check(int code, int expected = SQLITE_OK) {
	if (code != expected) {
		throw std::runtime_error("archive staging SQLite error " + std::to_string(code));
	}
}

void Execute(sqlite3 *db, const char *sql) {
	Check(sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
}

using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

Database Open(const fs::path &path, int flags) {
	sqlite3 *raw = nullptr;
	const auto utf8 = path.u8string();
	const auto code = sqlite3_open_v2(reinterpret_cast<const char*>(utf8.c_str()),
		&raw, flags | SQLITE_OPEN_NOFOLLOW, nullptr);
	Database db(raw, sqlite3_close);
	Check(code);
	return db;
}

Statement Prepare(sqlite3 *db, const char *sql) {
	sqlite3_stmt *raw = nullptr;
	Check(sqlite3_prepare_v2(db, sql, -1, &raw, nullptr));
	return Statement(raw, sqlite3_finalize);
}

void VerifySchema(sqlite3 *db) {
	auto schema = Prepare(db, "SELECT sql FROM main.sqlite_master");
	Check(sqlite3_step(schema.get()), SQLITE_ROW);
	const auto text = reinterpret_cast<const char*>(sqlite3_column_text(schema.get(), 0));
	if (!text || std::string_view(text, sqlite3_column_bytes(schema.get(), 0)) != kSchema
		|| sqlite3_step(schema.get()) != SQLITE_DONE) {
		throw std::runtime_error("not an archive staging database");
	}
}

class Transaction final {
public:
	explicit Transaction(sqlite3 *db) : _db(db) {
		Execute(_db, "BEGIN IMMEDIATE");
	}
	~Transaction() {
		if (_db) sqlite3_exec(_db, "ROLLBACK", nullptr, nullptr, nullptr);
	}
	void commit() {
		Execute(_db, "COMMIT");
		_db = nullptr;
	}
private:
	sqlite3 *_db;
};

void BindBlob(sqlite3_stmt *stmt, int index, const void *data, std::size_t size) {
	Check(sqlite3_bind_blob64(stmt, index, data, size, SQLITE_TRANSIENT));
}

} // namespace

ArchiveStagingResult StageArchiveRecovery(
		const fs::path &directory,
		std::uint64_t accountId,
		std::string tenant,
		std::string key,
		int pageSize,
		ArchiveRecovery::Page page) {
	if (!accountId || pageSize < 1 || pageSize > 8 || !page || directory.empty()) {
		throw std::invalid_argument("invalid archive staging configuration");
	}
	const auto openEvent = MakeArchiveRecoveryOpen(key, tenant);
	const auto path = fs::absolute(directory).lexically_normal();
	const auto created = fs::create_directory(path);
	if (!fs::is_directory(fs::symlink_status(path))) {
		throw std::runtime_error("not an archive staging directory");
	}
	const auto database = path / "archive-staging.sqlite3";
	if (!created) {
		if (!fs::is_regular_file(fs::symlink_status(database))
			|| fs::hard_link_count(database) != 1) {
			throw std::runtime_error("not a standalone archive staging file");
		}
		// Don't acquire a writable handle to a database with an unrelated schema.
		auto preflight = Open(database, SQLITE_OPEN_READONLY);
		VerifySchema(preflight.get());
	}
	auto db = Open(database, SQLITE_OPEN_READWRITE | (created ? SQLITE_OPEN_CREATE : 0));
	if (created) Execute(db.get(), kSchema);
	VerifySchema(db.get());
	Execute(db.get(), "PRAGMA synchronous=FULL");
	Transaction transaction(db.get());
	VerifySchema(db.get());
	auto find = Prepare(db.get(), "SELECT envelope_version=?3 AND ciphertext=?4 AND event_v2=?5 "
		"FROM recovered_archive_events WHERE tenant=?1 AND event_id=?2");
	auto insert = Prepare(db.get(), "INSERT INTO recovered_archive_events VALUES(?1,?2,?3,?4,?5)");
	const auto bind = [&](sqlite3_stmt *stmt, const OutboxEntry &row, const auto &plain) {
		Check(sqlite3_reset(stmt));
		BindBlob(stmt, 1, tenant.data(), tenant.size());
		BindBlob(stmt, 2, row.id.data(), row.id.size());
		Check(sqlite3_bind_int(stmt, 3, row.version));
		BindBlob(stmt, 4, row.ciphertext.data(), row.ciphertext.size());
		BindBlob(stmt, 5, plain.data(), plain.size());
	};
	ArchiveStagingResult result;
	while (true) {
		const auto rows = page(pageSize);
		if (rows.empty()) break;
		if (rows.size() > std::size_t(pageSize)) {
			throw std::runtime_error("invalid archive recovery page");
		}
		for (const auto &row : rows) {
			const auto plain = [&] {
				if (row.version == kProfileArchiveVersion) {
					auto opened = OpenProfileArchiveEvent(key, tenant, accountId, row);
					if (!opened) throw std::runtime_error("invalid profile archive row or account scope");
					return std::move(opened->plaintext);
				}
				auto bytes = openEvent(row);
				if (!bytes) throw std::runtime_error("unsupported or unauthenticated archive event");
				const auto event = DecodeArchiveEvent(*bytes);
				if (!event || !event->snapshot) throw std::runtime_error("full v2 archive event required");
				if (event->accountId != accountId) throw std::runtime_error("archive account mismatch");
				return std::move(*bytes);
			}();

			bind(find.get(), row, plain);
			const auto step = sqlite3_step(find.get());
			if (step == SQLITE_ROW) {
				if (sqlite3_column_int(find.get(), 0) != 1) {
					throw std::runtime_error("conflicting archive event identity");
				}
				Check(sqlite3_step(find.get()), SQLITE_DONE);
				++result.duplicates;
			} else {
				Check(step, SQLITE_DONE);
				bind(insert.get(), row, plain);
				Check(sqlite3_step(insert.get()), SQLITE_DONE);
				++result.inserted;
			}
		}
	}
	transaction.commit();
	return result;
}

ArchiveStagingResult StageArchiveRecovery(
		const fs::path &directory,
		std::uint64_t accountId,
		std::string tenant,
		std::string key,
		int pageSize,
		ArchiveConnector &archive) {
	archive.beginRecovery(tenant);
	try {
		return StageArchiveRecovery(directory, accountId, std::move(tenant),
			std::move(key), pageSize, [&archive](int limit) {
				auto rows = archive.nextRecoveryPage(limit);
				// Close the source successfully before committing local staging.
				if (rows.empty()) archive.endRecovery();
				return rows;
			});
	} catch (...) {
		archive.cancelRecovery();
		throw;
	}
}

} // namespace TeleForge::Cloud
