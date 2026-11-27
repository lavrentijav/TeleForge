#pragma once

#include "tfc/libs/sqlite/sqlite3.h"

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace TfDatabase::JournalBootstrap {

inline constexpr auto kBatchSize = 128;
inline constexpr auto kColumns =
	"fakeId,userId,dialogId,groupedId,peerId,fromId,topicId,messageId,date,flags,"
	"editDate,views,reactionsCount,fwdFlags,fwdFromId,fwdName,fwdDate,fwdPostAuthor,"
	"replyFlags,replyMessageId,replyPeerId,replyTopId,replyForumTopic,replySerialized,"
	"entityCreateDate,text,textEntities,mediaPath,hqThumbPath,documentType,"
	"documentSerialized,thumbsSerialized,documentAttributesSerialized,mimeType,contentHash";

inline void Check(sqlite3 *db, int result, int expected = SQLITE_OK) {
	if (result != expected) {
		throw std::runtime_error(db ? sqlite3_errmsg(db) : sqlite3_errstr(result));
	}
}

inline void Exec(sqlite3 *db, const std::string &sql) {
	Check(db, sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr));
}

inline std::optional<sqlite3_int64> Scalar(sqlite3 *db, const std::string &sql) {
	sqlite3_stmt *raw = nullptr;
	Check(db, sqlite3_prepare_v2(db, sql.c_str(), -1, &raw, nullptr));
	const auto statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>(
		raw, sqlite3_finalize);
	Check(db, sqlite3_step(raw), SQLITE_ROW);
	return sqlite3_column_type(raw, 0) == SQLITE_NULL
		? std::nullopt
		: std::optional<sqlite3_int64>(sqlite3_column_int64(raw, 0));
}

class Transaction final {
public:
	explicit Transaction(sqlite3 *db) : _db(db) {
		Exec(db, "BEGIN IMMEDIATE");
	}
	Transaction(const Transaction &) = delete;
	Transaction &operator=(const Transaction &) = delete;
	~Transaction() {
		if (_db) {
			sqlite3_exec(_db, "ROLLBACK", nullptr, nullptr, nullptr);
		}
	}
	void commit() {
		Exec(_db, "COMMIT");
		_db = nullptr;
	}
private:
	sqlite3 *_db;
};

inline std::string Project(const std::string &prefix) {
	auto result = prefix;
	for (const auto ch : std::string(kColumns)) {
		result += ch;
		if (ch == ',') {
			result += prefix;
		}
	}
	return result;
}

inline std::string Insert(const std::string &kind) {
	return std::string("INSERT INTO MessageMutationJournal(eventId,kind,")
		+ kColumns + ") SELECT lower(hex(randomblob(16)))," + kind + ',';
}

// Call after the unified schema is available. Persistent triggers cover writers
// on other connections, including imports that bypass the capture helpers.
inline void Install(sqlite3 *db) {
	const auto tables = { "EditedMessage", "DeletedMessage" };
	auto tx = Transaction(db);
	Exec(db, "CREATE TABLE IF NOT EXISTS MessageJournalBootstrapV1("
		"kind INTEGER PRIMARY KEY, ceiling INTEGER, cursor INTEGER,"
		"done INTEGER NOT NULL DEFAULT 0)");
	int i = 0;
	for (const auto *table : tables) {
		const auto kind = std::to_string(++i);
		const auto name = "tf_journal_v1_" + kind;
		const auto state = " FROM MessageJournalBootstrapV1 WHERE kind=" + kind;
		if (Scalar(db, "SELECT count(*) FROM sqlite_master WHERE type='trigger'"
				" AND name IN ('" + name + "_ai','" + name + "_au','"
				+ name + "_bu','" + name + "_bd','" + name + "_bi')") != 5) {
			// A source table rebuild can drop triggers. Replay current rows rather
			// than trusting a checkpoint from before the capture gap.
			Exec(db, "DELETE" + state);
		}
		Exec(db, "INSERT OR IGNORE INTO MessageJournalBootstrapV1(kind,ceiling)"
			" SELECT " + kind + ",max(fakeId) FROM " + table);
		const auto trigger = [&](const char *suffix, const char *timing,
				const std::string &body) {
			Exec(db, "CREATE TRIGGER IF NOT EXISTS " + name + suffix + ' '
				+ timing + " ON " + table + " BEGIN " + body + "; END");
		};
		const auto pending = [&](const std::string &id) {
			return "EXISTS(SELECT 1" + state + " AND done=0 AND " + id
				+ "<=ceiling AND (cursor IS NULL OR " + id + ">cursor))";
		};
		const auto saveOld = Insert(kind) + Project("OLD.")
			+ " WHERE " + pending("OLD.fakeId");
		trigger("_bu", "BEFORE UPDATE", saveOld);
		trigger("_bd", "BEFORE DELETE", saveOld);
		// REPLACE need not fire DELETE triggers when recursive_triggers is off.
		trigger("_bi", "BEFORE INSERT", Insert(kind) + Project("src.")
			+ " FROM " + table + " src WHERE src.fakeId=NEW.fakeId AND "
			+ pending("src.fakeId"));
		trigger("_ai", "AFTER INSERT", Insert(kind) + Project("NEW."));
		trigger("_au", "AFTER UPDATE", Insert(kind) + Project("NEW."));
	}
	tx.commit();
}

// Returns false once both fixed historical ranges have been processed.
inline bool Step(sqlite3 *db) {
	auto tx = Transaction(db);
	const auto next = Scalar(db, "SELECT min(kind) FROM MessageJournalBootstrapV1 WHERE done=0");
	if (!next) {
		tx.commit();
		return false;
	}
	const auto kind = std::to_string(*next);
	const auto state = " FROM MessageJournalBootstrapV1 WHERE kind=" + kind;
	const auto ceiling = Scalar(db, "SELECT ceiling" + state);
	const auto cursor = Scalar(db, "SELECT cursor" + state);
	const auto table = (*next == 1) ? "EditedMessage" : "DeletedMessage";
	const auto lower = cursor ? "fakeId>" + std::to_string(*cursor) + " AND " : "";
	const auto end = ceiling ? Scalar(db, std::string("SELECT max(fakeId) FROM (SELECT fakeId FROM ")
		+ table + " WHERE " + lower + "fakeId<=" + std::to_string(*ceiling)
		+ " ORDER BY fakeId LIMIT " + std::to_string(kBatchSize) + ')') : std::nullopt;
	const auto update = std::string("UPDATE MessageJournalBootstrapV1 SET ");
	if (end) {
		const auto last = std::to_string(*end);
		Exec(db, Insert(kind) + kColumns + " FROM " + table + " WHERE " + lower
			+ "fakeId<=" + last + " ORDER BY fakeId");
		Exec(db, update + "cursor=" + last + " WHERE kind=" + kind);
	} else {
		Exec(db, update + "done=1 WHERE kind=" + kind);
	}
	tx.commit();
	return true;
}

} // namespace TfDatabase::JournalBootstrap
