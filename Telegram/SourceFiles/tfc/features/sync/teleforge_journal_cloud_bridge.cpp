#include "tfc/features/sync/teleforge_journal_cloud_bridge.h"

#include "tfc/features/sync/teleforge_archive_crypto.h"
#include "tfc/features/sync/teleforge_cloud_drain.h"
#include "tfc/libs/sqlite/sqlite3.h"

#include <openssl/sha.h>

#include <cstdio>
#ifdef _WIN32
#include <filesystem>
#endif
#include <memory>
#include <limits>
#include <stdexcept>
#include <utility>

namespace TeleForge::Cloud {
namespace {

// Message snapshots are envelope version 1; version 2 belongs to profile and
// presence rows (kProfileArchiveVersion). Recovery tells them apart by it.
constexpr int kMessageEnvelopeVersion = 1;

void Check(bool ok) {
	if (!ok) throw std::runtime_error("journal cloud bridge storage or validation failure");
}
void Exec(sqlite3 *db, const char *sql) {
	Check(sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
}
class Statement final {
public:
	Statement(sqlite3 *db, const char *sql) { Check(sqlite3_prepare_v2(db, sql, -1, &_s, nullptr) == SQLITE_OK); }
	~Statement() { sqlite3_finalize(_s); }
	sqlite3_stmt *get() const { return _s; }
	void text(int i, const std::string &s) { Check(sqlite3_bind_text(_s, i, s.data(), int(s.size()), SQLITE_TRANSIENT) == SQLITE_OK); }
	int step() { const auto r = sqlite3_step(_s); Check(r == SQLITE_ROW || r == SQLITE_DONE); return r; }
private:
	sqlite3_stmt *_s = nullptr;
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
	Statement s(db, sql);
	Check(s.step() == SQLITE_ROW);
	return sqlite3_column_int(s.get(), 0);
}
sqlite3 *Connect(const std::string &path) {
	sqlite3 *db = nullptr;
	if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
		if (db) sqlite3_close(db);
		throw std::runtime_error("journal cloud bridge open failed");
	}
	try {
		sqlite3_busy_timeout(db, 1000);
		Statement s(db, "PRAGMA journal_mode");
		Check(s.step() == SQLITE_ROW);
		const auto text = reinterpret_cast<const char*>(sqlite3_column_text(s.get(), 0));
		const auto mode = std::string(text ? text : "");
		Check(mode == "delete" || mode == "truncate" || mode == "persist" || mode == "wal");
		Exec(db, "PRAGMA synchronous=FULL");
		Check(Scalar(db, "PRAGMA synchronous") == 2);
	} catch (...) { sqlite3_close(db); throw; }
	return db;
}

void BindInt(Statement &s, int i, std::int64_t value) {
	Check(sqlite3_bind_int64(s.get(), i, value) == SQLITE_OK);
}
std::string Text(sqlite3_stmt *s, int col) {
	const auto data = reinterpret_cast<const char*>(sqlite3_column_text(s, col));
	return data ? std::string(data, sqlite3_column_bytes(s, col)) : std::string();
}
std::vector<std::uint8_t> Blob(sqlite3_stmt *s, int col) {
	const auto data = static_cast<const std::uint8_t*>(sqlite3_column_blob(s, col));
	return data ? std::vector<std::uint8_t>(data, data + sqlite3_column_bytes(s, col))
		: std::vector<std::uint8_t>();
}
struct SourceRow {
	std::int64_t sequence = 0;
	std::string id;
	ArchiveEvent event;
};
SourceRow Next(sqlite3 *db, std::int64_t account, std::int64_t after) {
	// Read only fields actually persisted by MessageMutationJournal. The
	// v2-only postAuthor/replyMarkup fields default empty in this schema.
	Statement query(db, "SELECT id,eventId,kind,dialogId,messageId,editDate,text,textEntities,"
		"fakeId,userId,groupedId,peerId,fromId,topicId,date,flags,views,reactionsCount,"
		"fwdFlags,fwdFromId,fwdName,fwdDate,fwdPostAuthor,replyFlags,replyMessageId,"
		"replyPeerId,replyTopId,replyForumTopic,replySerialized,entityCreateDate,"
		"mediaPath,hqThumbPath,documentType,documentSerialized,thumbsSerialized,"
		"documentAttributesSerialized,mimeType,contentHash "
		"FROM MessageMutationJournal WHERE id>? AND userId=? ORDER BY id LIMIT 1");
	BindInt(query, 1, after);
	BindInt(query, 2, account);
	if (query.step() == SQLITE_DONE) return {};
	const auto s = query.get();
	const auto i = [=](int col) { return sqlite3_column_int(s, col); };
	const auto n = [=](int col) { return sqlite3_column_int64(s, col); };
	const auto kind = n(2);
	if (kind != int(ArchiveEventKind::EditedMessage)
		&& kind != int(ArchiveEventKind::DeletedMessage)
		&& kind != int(ArchiveEventKind::ObservedMessage)) {
		throw std::runtime_error("unsupported journal event kind");
	}
	SourceRow row;
	row.sequence = n(0);
	row.id = Text(s, 1);
	auto &e = row.event;
	e.kind = static_cast<ArchiveEventKind>(kind);
	e.accountId = account;
	e.dialogId = n(3); e.messageId = i(4); e.editDate = i(5);
	e.text = Text(s, 6); e.textEntities = Blob(s, 7);
	auto &v = e.snapshot.emplace();
	v.fakeId = n(8); v.userId = n(9); v.groupedId = n(10);
	v.peerId = n(11); v.fromId = n(12); v.topicId = n(13);
	v.date = i(14); v.flags = i(15); v.views = i(16); v.reactionsCount = i(17);
	v.fwdFlags = i(18); v.fwdFromId = n(19); v.fwdName = Text(s, 20);
	v.fwdDate = i(21); v.fwdPostAuthor = Text(s, 22); v.replyFlags = i(23);
	v.replyMessageId = i(24); v.replyPeerId = n(25); v.replyTopId = i(26);
	v.replyForumTopic = i(27) != 0; v.replySerialized = Blob(s, 28);
	v.entityCreateDate = i(29); v.mediaPath = Text(s, 30); v.hqThumbPath = Text(s, 31);
	v.documentType = i(32); v.documentSerialized = Blob(s, 33);
	v.thumbsSerialized = Blob(s, 34); v.documentAttributesSerialized = Blob(s, 35);
	v.mimeType = Text(s, 36); v.contentHash = Text(s, 37);
	return row;
}

} // namespace

JournalCloudBridge::JournalCloudBridge(sqlite3 *db) : _db(db) {}
JournalCloudBridge::JournalCloudBridge(JournalCloudBridge &&other) noexcept : _db(std::exchange(other._db, nullptr)) {}
JournalCloudBridge::~JournalCloudBridge() { if (_db) sqlite3_close(_db); }

JournalCloudBridge JournalCloudBridge::Create(const std::string &path) {
#ifdef _WIN32
	auto file = _wfopen(std::filesystem::u8path(path).c_str(), L"wbx");
#else
	auto file = std::fopen(path.c_str(), "wbx");
#endif
	Check(file != nullptr);
	Check(std::fclose(file) == 0);
	auto result = JournalCloudBridge(Connect(path));
	Transaction tx(result._db);
	Exec(result._db, "PRAGMA application_id=1413890883; PRAGMA user_version=1;"
		"CREATE TABLE staged (id TEXT PRIMARY KEY NOT NULL, tenant TEXT NOT NULL, account INTEGER NOT NULL, ciphertext BLOB NOT NULL)");
	tx.commit();
	return result;
}
JournalCloudBridge JournalCloudBridge::Open(const std::string &path) {
	auto result = JournalCloudBridge(Connect(path));
	Check(Scalar(result._db, "PRAGMA application_id") == 1413890883);
	Check(Scalar(result._db, "PRAGMA user_version") == 1);
	return result;
}

void JournalCloudBridge::enqueue(Outbox &outbox, std::string_view key,
		const std::string &tenant, std::uint64_t accountId,
		const std::string &eventId, const ArchiveEvent &event) {
	Check(_db && key.size() == 32 && !tenant.empty() && tenant.size() <= 1024
		&& !eventId.empty() && eventId.size() <= 1024
		&& accountId > 0 && accountId <= std::uint64_t(std::numeric_limits<std::int64_t>::max())
		&& event.accountId == accountId && event.snapshot
		&& event.snapshot->userId > 0 && std::uint64_t(event.snapshot->userId) == accountId);
	const auto plaintext = EncodeArchiveEvent(event);
	Check(plaintext.has_value());
	std::vector<std::uint8_t> envelope;
	{
		Transaction tx(_db);
		Statement query(_db, "SELECT tenant,account,ciphertext FROM staged WHERE id=?");
		query.text(1, eventId);
		if (query.step() == SQLITE_ROW) {
			const auto tenantData = reinterpret_cast<const char*>(sqlite3_column_text(query.get(), 0));
			const auto tenantSize = sqlite3_column_bytes(query.get(), 0);
			const auto data = static_cast<const std::uint8_t*>(sqlite3_column_blob(query.get(), 2));
			const auto size = sqlite3_column_bytes(query.get(), 2);
			Check(tenantData && std::string(tenantData, tenantSize) == tenant
				&& sqlite3_column_int64(query.get(), 1) == std::int64_t(accountId) && data && size > 0);
			envelope.assign(data, data + size);
			const auto decrypted = ArchiveCrypto::Decrypt(key, tenant, eventId, kMessageEnvelopeVersion, envelope);
			Check(decrypted && *decrypted == *plaintext);
		} else {
			const auto encrypted = ArchiveCrypto::Encrypt(key, tenant, eventId, kMessageEnvelopeVersion, *plaintext);
			Check(encrypted.has_value());
			envelope = *encrypted;
			Statement insert(_db, "INSERT INTO staged(id,tenant,account,ciphertext) VALUES(?,?,?,?)");
			insert.text(1, eventId); insert.text(2, tenant);
			Check(sqlite3_bind_int64(insert.get(), 3, std::int64_t(accountId)) == SQLITE_OK);
			Check(sqlite3_bind_blob(insert.get(), 4, envelope.data(), int(envelope.size()), SQLITE_TRANSIENT) == SQLITE_OK);
			Check(insert.step() == SQLITE_DONE);
		}
		tx.commit();
	}
	outbox.enqueue({ eventId, kMessageEnvelopeVersion, std::move(envelope) });
}

int JournalCloudBridge::uploadBatch(const std::string &journalPath,
		Outbox &outbox, CloudDrain &drain, std::string_view key,
		const std::string &tenant, std::uint64_t accountId,
		const std::string &destination, int limit) {
	if (key.size() != 32) throw std::runtime_error("archive passphrase key is unavailable");
	Check(accountId > 0 && accountId <= std::uint64_t(std::numeric_limits<std::int64_t>::max())
		&& limit > 0 && limit <= CloudDrain::kMaxBatch);
	const auto account = std::int64_t(accountId);
	sqlite3 *raw = nullptr;
	const auto opened = sqlite3_open_v2(journalPath.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
	const auto journal = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>(raw, sqlite3_close);
	if (opened != SQLITE_OK) throw std::runtime_error("cannot open the mutation journal read-only");
	sqlite3_busy_timeout(raw, 1000);
	sqlite3_limit(raw, SQLITE_LIMIT_LENGTH, 17 * 1024 * 1024);
	Exec(_db, "CREATE TABLE IF NOT EXISTS archive_key (tenant TEXT PRIMARY KEY,"
		"account INTEGER NOT NULL, fingerprint BLOB NOT NULL);"
		"CREATE TABLE IF NOT EXISTS progress (destination TEXT PRIMARY KEY,"
		"seq INTEGER NOT NULL, event TEXT NOT NULL)");
	unsigned char fingerprint[SHA256_DIGEST_LENGTH];
	SHA256(reinterpret_cast<const unsigned char*>(key.data()), key.size(), fingerprint);
	{
		Transaction tx(_db);
		Statement insert(_db, "INSERT OR IGNORE INTO archive_key VALUES(?,?,?)");
		insert.text(1, tenant);
		BindInt(insert, 2, account);
		Check(sqlite3_bind_blob(insert.get(), 3, fingerprint, sizeof(fingerprint), SQLITE_TRANSIENT) == SQLITE_OK);
		Check(insert.step() == SQLITE_DONE);
		Statement query(_db, "SELECT account,fingerprint FROM archive_key WHERE tenant=?");
		query.text(1, tenant);
		Check(query.step() == SQLITE_ROW && sqlite3_column_int64(query.get(), 0) == account);
		if (Blob(query.get(), 1) != std::vector<std::uint8_t>(fingerprint, fingerprint + sizeof(fingerprint))) {
			throw std::runtime_error("archive key differs from the key pinned for this journal");
		}
		tx.commit();
	}
	std::int64_t sequence = 0;
	std::string lastId;
	{
		Statement query(_db, "SELECT seq,event FROM progress WHERE destination=?");
		query.text(1, destination);
		if (query.step() == SQLITE_ROW) {
			sequence = sqlite3_column_int64(query.get(), 0);
			lastId = Text(query.get(), 1);
			if (!outbox.contains(lastId)) {
				throw std::runtime_error("archive outbox is missing the progress entry; restore the matching outbox");
			}
			Statement anchor(raw, "SELECT eventId FROM MessageMutationJournal WHERE id=? AND userId=?");
			BindInt(anchor, 1, sequence); BindInt(anchor, 2, account);
			if (anchor.step() != SQLITE_ROW || Text(anchor.get(), 0) != lastId) {
				throw std::runtime_error("journal and archive progress no longer match; restore them together");
			}
		}
	}
	for (auto count = 0; count != limit; ++count) {
		const auto pending = outbox.pending(1);
		if (pending.empty() || pending.front().id != lastId) {
			const auto row = Next(raw, account, sequence);
			if (!pending.empty() && pending.front().id != row.id) {
				throw std::runtime_error("journal progress and pending outbox entry do not match");
			}
			if (!row.sequence) return count;
			enqueue(outbox, key, tenant, accountId, row.id, row.event);
			// If interrupted before this commit, the next run stages the same
			// row again and verifies that the pending ciphertext is identical.
			Transaction tx(_db);
			Statement update(_db, "INSERT OR REPLACE INTO progress VALUES(?,?,?)");
			update.text(1, destination); BindInt(update, 2, row.sequence); update.text(3, row.id);
			Check(update.step() == SQLITE_DONE);
			tx.commit();
			sequence = row.sequence;
			lastId = row.id;
		}
		// If interrupted after cursor commit (including after remote commit),
		// retry the exact pending entry before reading another journal row.
		Check(drain.drain(1) == 1);
	}
	return limit;
}

} // namespace TeleForge::Cloud
