// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "tfc/data/tf_database.h"
#include "tfc/features/archive/archive_search_service.h"

#include "tfc/data/tf_content_hash.h"
#include "tfc/data/tf_journal_bootstrap.h"
#include "tfc/data/entities.h"
#include "tfc/features/teleforge/teleforge_unified_db.h"
#include "base/unixtime.h"
#include "logs.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QFile>
#include <QtCore/QTimer>
#include <QtCore/QUuid>

#include <atomic>

#include <map>
#include <set>
#include <tuple>
#include <utility>

using namespace sqlite_orm;

namespace {
auto &db() {
	return TeleForge::Storage::Db();
}

struct Tx {
	explicit Tx(decltype(db()) &store) : store(store) {
		store.begin_transaction();
	}
	Tx(const Tx &) = delete;
	Tx &operator=(const Tx &) = delete;
	~Tx() {
		if (!committed) {
			try {
				store.rollback();
			} catch (const std::exception &ex) {
				LOG(("Rollback failed: %1").arg(ex.what()));
			}
		}
	}
	void commit() {
		store.commit();
		committed = true;
	}

	decltype(db()) &store;
	bool committed = false;
};
template <typename Message, typename ComputeHash>
void BackfillContentHashes(decltype(db()) &store, ComputeHash compute) {
	for (auto &row : store.get_all<Message>(
			where(column<Message>(&Message::contentHash) == std::string()))) {
		row.contentHash = compute(row);
		store.update(row);
	}
}

void RunMigrations(decltype(db()) &store) {
	constexpr auto kLatestVersion = 3;
	auto tx = Tx(store);
	const auto version = store.get_pointer<TfDataSchemaVersion>(1);
	if (version && version->version >= kLatestVersion) {
		tx.commit();
		return;
	}

	// The unified schema already manages RegexFilter's primary key.
	// Retry the hash backfill for V2 profiles, which could record success
	// even when updating the message rows failed.
	BackfillContentHashes<EditedMessage>(store, TfContentHash::ComputeEdited);
	BackfillContentHashes<DeletedMessage>(store, TfContentHash::ComputeDeleted);
	store.replace(TfDataSchemaVersion{ 1, kLatestVersion });
	tx.commit();
	LOG(("Ayu message store migrated to version %1").arg(kLatestVersion));
}

void ContinueJournalBootstrap(const std::string &path, bool installed) {
	using namespace TfDatabase::JournalBootstrap;
	auto delay = 10;
	try {
		sqlite3 *raw = nullptr;
		const auto result = sqlite3_open_v2(
			path.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr);
		const auto connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>(
			raw, sqlite3_close);
		Check(raw, result);
		// Do not wait for a busy writer on the application thread.
		if (!installed) {
			Install(raw);
			installed = true;
		} else if (!Step(raw)) {
			return;
		}
	} catch (const std::exception &ex) {
		LOG(("Message journal bootstrap will retry: %1").arg(ex.what()));
		delay = 5000;
		installed = false;
	}
	QTimer::singleShot(delay, QCoreApplication::instance(), [=] {
		ContinueJournalBootstrap(path, installed);
	});
}

} // namespace

namespace TfDatabase {

void initialize() {
	try {
		RunMigrations(db());
	} catch (const std::exception &ex) {
		LOG(("Ayu message store migration failed: %1").arg(ex.what()));
			}
			ContinueJournalBootstrap(
				TeleForge::Storage::databasePath().toUtf8().toStdString(), false);
		}

bool addEditedMessage(const EditedMessage &message) {
	try {
		auto row = message;
		if (row.contentHash.empty()) {
			row.contentHash = TfContentHash::ComputeEdited(row);
		}
		auto tx = Tx(db());
		db().insert(row);
		row.fakeId = db().last_insert_rowid();
		MessageMutationJournal event;
		static_cast<TfMessageBase&>(event) = row;
		event.eventId = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
		event.kind = 1;
		db().insert(event);
		tx.commit();
		return true;
	} catch (const std::exception &ex) {
		LOG(("Failed to save edited message and journal: %1").arg(ex.what()));
		return false;
	}
}

std::vector<EditedMessage> getEditedMessages(TfId userId, TfId dialogId, TfId messageId, TfId minId, TfId maxId, int totalLimit) {
	return db().get_all<EditedMessage>(
		where(
			column<EditedMessage>(&EditedMessage::userId) == userId and
			column<EditedMessage>(&EditedMessage::dialogId) == dialogId and
			column<EditedMessage>(&EditedMessage::messageId) == messageId and
			(column<EditedMessage>(&EditedMessage::fakeId) > minId or minId == 0) and
			(column<EditedMessage>(&EditedMessage::fakeId) < maxId or maxId == 0)
		),
		order_by(column<EditedMessage>(&EditedMessage::fakeId)).desc(),
		limit(totalLimit)
	);
}

bool hasRevisions(TfId userId, TfId dialogId, TfId messageId) {
	try {
		return !db().select(
			columns(column<EditedMessage>(&EditedMessage::messageId)),
			where(
				column<EditedMessage>(&EditedMessage::userId) == userId and
				column<EditedMessage>(&EditedMessage::dialogId) == dialogId and
				column<EditedMessage>(&EditedMessage::messageId) == messageId
			),
			limit(1)
		).empty();
	} catch (std::exception &ex) {
		LOG(("Failed to check if message has revisions: %1").arg(ex.what()));
		return false;
	}
}

namespace {
std::atomic<unsigned long long> gDeletedRevision{ 0 };
} // namespace

bool addDeletedMessage(const DeletedMessage &message) {
	try {
		auto row = message;
		if (row.contentHash.empty()) {
			row.contentHash = TfContentHash::ComputeDeleted(row);
		}
		auto tx = Tx(db());
		db().insert(row);
		row.fakeId = db().last_insert_rowid();
		MessageMutationJournal event;
		static_cast<TfMessageBase&>(event) = row;
		event.eventId = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
		event.kind = 2;
		db().insert(event);
		tx.commit();
		gDeletedRevision.fetch_add(1, std::memory_order_relaxed);
		return true;
	} catch (const std::exception &ex) {
		LOG(("Failed to save deleted message and journal: %1").arg(ex.what()));
		return false;
	}
}

unsigned long long deletedMessagesRevision() {
	return gDeletedRevision.load(std::memory_order_relaxed);
}

std::vector<DeletedMessage> getDeletedMessages(TfId userId, TfId dialogId, TfId topicId, TfId minId, TfId maxId, int totalLimit, const std::string &searchQuery) {
	if (searchQuery.empty()) {
		return db().get_all<DeletedMessage>(
			where(
				column<DeletedMessage>(&DeletedMessage::userId) == userId and
				column<DeletedMessage>(&DeletedMessage::dialogId) == dialogId and
				(column<DeletedMessage>(&DeletedMessage::topicId) == topicId or topicId == 0) and
				(column<DeletedMessage>(&DeletedMessage::messageId) > minId or minId == 0) and
				(column<DeletedMessage>(&DeletedMessage::messageId) < maxId or maxId == 0)
			),
			order_by(column<DeletedMessage>(&DeletedMessage::messageId)).desc(),
			limit(totalLimit)
		);
	}

	// Word search with morphology (any form of a word finds any other). If the
	// index cannot be used, fall back to the plain substring match below.
	try {
		const auto ids = TeleForge::Archive::SearchService::deletedMessageIds(userId, dialogId, searchQuery);
		if (ids.empty()) {
			return {};
		}
		auto messageIds = std::vector<int>(ids.begin(), ids.end());
		return db().get_all<DeletedMessage>(
			where(
				column<DeletedMessage>(&DeletedMessage::userId) == userId and
				column<DeletedMessage>(&DeletedMessage::dialogId) == dialogId and
				(column<DeletedMessage>(&DeletedMessage::topicId) == topicId or topicId == 0) and
				(column<DeletedMessage>(&DeletedMessage::messageId) > minId or minId == 0) and
				(column<DeletedMessage>(&DeletedMessage::messageId) < maxId or maxId == 0) and
				in(column<DeletedMessage>(&DeletedMessage::messageId), messageIds)
			),
			order_by(column<DeletedMessage>(&DeletedMessage::messageId)).desc(),
			limit(totalLimit)
		);
	} catch (const std::exception &ex) {
		LOG(("TeleForge search: falling back to substring match: %1").arg(ex.what()));
	}

	std::string escaped;
	escaped.reserve(searchQuery.size());
	for (const auto c : searchQuery) {
		if (c == '%' || c == '_' || c == '\\') {
			escaped += '\\';
		}
		escaped += c;
	}
	const auto pattern = "%" + escaped + "%";
	return db().get_all<DeletedMessage>(
		where(
			column<DeletedMessage>(&DeletedMessage::userId) == userId and
			column<DeletedMessage>(&DeletedMessage::dialogId) == dialogId and
			(column<DeletedMessage>(&DeletedMessage::topicId) == topicId or topicId == 0) and
			(column<DeletedMessage>(&DeletedMessage::messageId) > minId or minId == 0) and
			(column<DeletedMessage>(&DeletedMessage::messageId) < maxId or maxId == 0) and
			like(column<DeletedMessage>(&DeletedMessage::text), pattern, "\\")
		),
		order_by(column<DeletedMessage>(&DeletedMessage::messageId)).desc(),
		limit(totalLimit)
	);
}

std::vector<DeletedMessage> readDeletedForExport(
		const std::string &databasePath,
		TfId userId,
		TfId dialogId,
		TfId topicId) {
	auto storage = TeleForge::Storage::MakeUnifiedStorage(databasePath);
	return storage.get_all<DeletedMessage>(where(
		column<DeletedMessage>(&DeletedMessage::userId) == userId
		&& column<DeletedMessage>(&DeletedMessage::dialogId) == dialogId
		&& (column<DeletedMessage>(&DeletedMessage::topicId) == topicId || topicId == 0)));
}

TfId forEachDeletedAfter(TfId after, const std::function<void(const TfMessageBase &)> &each) {
	auto last = after;
	for (;;) {
		auto rows = db().get_all<DeletedMessage>(
			where(column<DeletedMessage>(&DeletedMessage::fakeId) > last),
			order_by(column<DeletedMessage>(&DeletedMessage::fakeId)),
			limit(500));
		for (const auto &row : rows) {
			each(row);
			last = row.fakeId;
		}
		if (rows.size() < 500) {
			return last;
		}
	}
}

TfId forEachEditedAfter(TfId after, const std::function<void(const TfMessageBase &)> &each) {
	auto last = after;
	for (;;) {
		auto rows = db().get_all<EditedMessage>(
			where(column<EditedMessage>(&EditedMessage::fakeId) > last),
			order_by(column<EditedMessage>(&EditedMessage::fakeId)),
			limit(500));
		for (const auto &row : rows) {
			each(row);
			last = row.fakeId;
		}
		if (rows.size() < 500) {
			return last;
		}
	}
}

bool hasDeletedMessages(TfId userId, TfId dialogId, TfId topicId) {
	try {
		return !db().select(
			columns(column<DeletedMessage>(&DeletedMessage::dialogId)),
			where(
				column<DeletedMessage>(&DeletedMessage::userId) == userId and
				column<DeletedMessage>(&DeletedMessage::dialogId) == dialogId and
				(column<DeletedMessage>(&DeletedMessage::topicId) == topicId or topicId == 0)
			),
			limit(1)
		).empty();
	} catch (std::exception &ex) {
		LOG(("Failed to check if dialog has deleted message: %1").arg(ex.what()));
		return false;
	}
}

template<typename T>
std::vector<T> getAllT() {
	try {
		return db().get_all<T>();
	} catch (std::exception &ex) {
		LOG(("Failed to get all: %1").arg(ex.what()));
		return {};
	}
}

std::vector<RegexFilter> getAllRegexFilters() {
	return getAllT<RegexFilter>();
}

std::vector<RegexFilterGlobalExclusion> getAllFiltersExclusions() {
	return getAllT<RegexFilterGlobalExclusion>();
}

std::vector<RegexFilter> getExcludedByDialogId(TfId dialogId) {
	try {
		return db().get_all<RegexFilter>(
			where(in(&RegexFilter::id,
					 db().select(columns(&RegexFilterGlobalExclusion::filterId),
									where(is_equal(&RegexFilterGlobalExclusion::dialogId, dialogId))
					 )
			))
		);
	} catch (std::exception &ex) {
		LOG(("Failed to get excluded by dialog id: %1").arg(ex.what()));
		return {};
	}
}

int getCount() {
	try {
		return db().count<RegexFilter>();
	} catch (std::exception &ex) {
		LOG(("Failed to get count: %1").arg(ex.what()));
		return 0;
	}
}

RegexFilter getById(std::vector<char> id) {
	try {
		return db().get<RegexFilter>(
			where(column<RegexFilter>(&RegexFilter::id) == std::move(id))
		);
	} catch (std::exception &ex) {
		LOG(("Failed to get filters by id: %1").arg(ex.what()));
		return {};
	}
}

std::vector<RegexFilter> getShared() {
	try {
		return db().get_all<RegexFilter>(
			where(is_null(column<RegexFilter>(&RegexFilter::dialogId)))
		);
	} catch (std::exception &ex) {
		LOG(("Failed to get shared filters: %1").arg(ex.what()));
		return {};
	}
}

std::vector<RegexFilter> getByDialogId(TfId dialogId) {
	try {
		return db().get_all<RegexFilter>(
			where(column<RegexFilter>(&RegexFilter::dialogId) == dialogId)
		);
	} catch (std::exception &ex) {
		LOG(("Failed to get filters by dialog id: %1").arg(ex.what()));
		return {};
	}
}

void addRegexFilter(const RegexFilter &filter) {
	try {
		db().begin_transaction();
		db().replace(filter); // we're using replace as we set std::vector<char> as primary key
		db().commit();
	} catch (std::exception &ex) {
		db().rollback();
		LOG(("Failed to save regex filter for some reason: %1").arg(ex.what()));
	}
}

void addRegexExclusion(const RegexFilterGlobalExclusion &exclusion) {
	try {
		auto tx = Tx(db());
		db().insert(exclusion);
		tx.commit();
	} catch (std::exception &ex) {
		LOG(("Failed to save regex filter exclusion for some reason: %1").arg(ex.what()));
	}
}

void updateRegexFilter(const RegexFilter &filter) {
	try {
		db().update_all(
			set(
				c(&RegexFilter::text) = filter.text,
				c(&RegexFilter::enabled) = filter.enabled,
				c(&RegexFilter::reversed) = filter.reversed,
				c(&RegexFilter::caseInsensitive) = filter.caseInsensitive,
				c(&RegexFilter::dialogId) = filter.dialogId
			),
			where(c(&RegexFilter::id) == filter.id)
		);
	} catch (std::exception &ex) {
		LOG(("Failed to update regex filter for some reason: %1").arg(ex.what()));
	}
}

void deleteFilter(const std::vector<char> &id) {
	try {
		db().remove_all<RegexFilter>(
			where(column<RegexFilter>(&RegexFilter::id) == id)
		);
	} catch (std::exception &ex) {
		LOG(("Failed to delete regex filter for some reason: %1").arg(ex.what()));
	}
}

void deleteExclusionsByFilterId(const std::vector<char> &id) {
	try {
		db().remove_all<RegexFilterGlobalExclusion>(
			where(column<RegexFilterGlobalExclusion>(&RegexFilterGlobalExclusion::filterId) == id)
		);
	} catch (std::exception &ex) {
		LOG(("Failed to delete regex filter exclusion by filter id for some reason: %1").arg(ex.what()));
	}
}

void deleteExclusion(TfId dialogId, std::vector<char> filterId) {
	try {
		db().remove_all<RegexFilterGlobalExclusion>(
			where(column<RegexFilterGlobalExclusion>(&RegexFilterGlobalExclusion::filterId) == filterId and
				column<RegexFilterGlobalExclusion>(&RegexFilterGlobalExclusion::dialogId) == dialogId
			)
		);
	} catch (std::exception &ex) {
		LOG(("Failed to delete regex filter exclusion for some reason: %1").arg(ex.what()));
	}
}

void deleteAllFilters() {
	try {
		db().remove_all<RegexFilter>();
	} catch (std::exception &ex) {
		LOG(("Failed to delete all regex filter for some reason: %1").arg(ex.what()));
	}
}

void deleteAllExclusions() {
	try {
		db().remove_all<RegexFilterGlobalExclusion>();
	} catch (std::exception &ex) {
		LOG(("Failed to delete all regex filter exclusions for some reason: %1").arg(ex.what()));
	}
}

bool hasFilters() {
	try {
		return !db().select(
			columns(column<RegexFilter>(&RegexFilter::id)),
			limit(1)
		).empty();
	} catch (std::exception &ex) {
		LOG(("Failed to check if there's any filters: %1").arg(ex.what()));
		return false;
	}
}

bool hasPerDialogFilters() {
	try {
		return
			!db().select(
				columns(column<RegexFilter>(&RegexFilter::id)),
				where(is_not_null(column<RegexFilter>(&RegexFilter::dialogId))),
				limit(1)
			).empty() ||
			!db().select(
				columns(column<RegexFilterGlobalExclusion>(&RegexFilterGlobalExclusion::fakeId)),
				limit(1)
			).empty();
	} catch (std::exception &ex) {
		LOG(("Failed to check if there's any filters: %1").arg(ex.what()));
		return false;
	}
}

void insertOnlineEvent(const OnlineEvent &event) {
	try {
		db().insert(event);
	} catch (const std::exception &ex) {
		LOG(("Failed to insert OnlineEvent: %1").arg(ex.what()));
	}
}

std::vector<OnlineEvent> loadOnlineEventsForUser(TfId userId, int sinceTs) {
	try {
		return db().get_all<OnlineEvent>(
			where(
				column<OnlineEvent>(&OnlineEvent::userId) == userId
				and column<OnlineEvent>(&OnlineEvent::timestamp) >= sinceTs),
			order_by(column<OnlineEvent>(&OnlineEvent::timestamp)).desc(),
			limit(500));
	} catch (const std::exception &ex) {
		LOG(("Failed to load OnlineEvent: %1").arg(ex.what()));
		return {};
	}
}

std::optional<int> manualLastSeenForUser(TfId userId) {
	try {
		const auto rows = db().select(
			columns(column<OnlineEvent>(&OnlineEvent::manualLastSeen)),
			where(
				column<OnlineEvent>(&OnlineEvent::userId) == userId
				and column<OnlineEvent>(&OnlineEvent::manualLastSeen) > 0),
			order_by(column<OnlineEvent>(&OnlineEvent::manualLastSeen)).desc(),
			limit(1));
		if (rows.empty()) {
			return std::nullopt;
		}
		return std::get<0>(rows.front());
	} catch (const std::exception &ex) {
		LOG(("Failed manualLastSeenForUser: %1").arg(ex.what()));
		return std::nullopt;
	}
}

void upsertSpyTarget(TfId userId, bool enabled) {
	try {
		SpyTarget row{ userId, enabled, base::unixtime::now() };
		db().replace(row);
	} catch (const std::exception &ex) {
		LOG(("Failed upsertSpyTarget: %1").arg(ex.what()));
	}
}

bool hasSpyTargetOverride(TfId userId) {
	try {
		return db().get_pointer<SpyTarget>(userId) != nullptr;
	} catch (const std::exception &ex) {
		LOG(("Failed hasSpyTargetOverride: %1").arg(ex.what()));
		return false;
	}
}

bool isSpyTargetEnabled(TfId userId) {
	try {
		if (const auto row = db().get_pointer<SpyTarget>(userId)) {
			return row->enabled;
		}
	} catch (const std::exception &ex) {
		LOG(("Failed isSpyTargetEnabled: %1").arg(ex.what()));
	}
	return false;
}

void purgeOnlineEventsBefore(int timestamp) {
	try {
		db().remove_all<OnlineEvent>(
			where(column<OnlineEvent>(&OnlineEvent::timestamp) < timestamp));
	} catch (const std::exception &ex) {
		LOG(("Failed purgeOnlineEventsBefore: %1").arg(ex.what()));
	}
}

void insertGhostReadBatch(const std::vector<GhostReadMessage> &rows) {
	if (rows.empty()) {
		return;
	}
	try {
		auto peers = std::set<std::pair<TfId, TfId>>();
		for (const auto &row : rows) {
			peers.emplace(row.accountId, row.peerId);
		}
		auto known = std::map<std::tuple<TfId, TfId, int>, GhostReadMessage>();
		auto seen = std::set<std::tuple<TfId, TfId, int>>();
		for (const auto &[accountId, peerId] : peers) {
			const auto existing = db().get_all<GhostReadMessage>(
				where(
					column<GhostReadMessage>(&GhostReadMessage::accountId) == accountId
					and column<GhostReadMessage>(&GhostReadMessage::peerId) == peerId));
			for (const auto &row : existing) {
				const auto key = std::make_tuple(row.accountId, row.peerId, row.msgId);
				seen.emplace(key);
				known.emplace(key, row);
			}
		}
		auto tx = Tx(db());
		auto fresh = std::vector<GhostReadMessage>();
		fresh.reserve(rows.size());
		for (const auto &row : rows) {
			const auto key = std::make_tuple(row.accountId, row.peerId, row.msgId);
			if (const auto i = known.find(key); i != end(known)) {
				if (row.readAt > i->second.readAt) {
					auto updated = i->second;
					updated.readAt = row.readAt;
					db().update(updated);
				}
				continue;
			}
			if (!seen.emplace(key).second) {
				continue;
			}
			known.emplace(key, row);
			fresh.push_back(row);
		}
		// One multi-row statement instead of a statement per message: the queue
		// is drained in batches, so this is the difference between N round trips
		// through the sqlite wrapper and one.
		if (!fresh.empty()) {
			db().insert_range(fresh.begin(), fresh.end());
		}
		tx.commit();
	} catch (const std::exception &ex) {
		LOG(("Failed insertGhostReadBatch: %1").arg(ex.what()));
	}
}

bool hasGhostRead(TfId accountId) {
	try {
		return !db().select(
			columns(column<GhostReadMessage>(&GhostReadMessage::fakeId)),
			where(column<GhostReadMessage>(&GhostReadMessage::accountId) == accountId),
			limit(1)).empty();
	} catch (const std::exception &ex) {
		LOG(("Failed hasGhostRead: %1").arg(ex.what()));
		return false;
	}
}

std::vector<GhostReadMessage> loadGhostReadForAccount(TfId accountId) {
	try {
		return db().get_all<GhostReadMessage>(
			where(column<GhostReadMessage>(&GhostReadMessage::accountId) == accountId),
			order_by(column<GhostReadMessage>(&GhostReadMessage::msgId)).asc());
	} catch (const std::exception &ex) {
		LOG(("Failed loadGhostReadForAccount: %1").arg(ex.what()));
		return {};
	}
}

std::vector<GhostReadMessage> loadGhostReadForPeer(TfId accountId, TfId peerId) {
	try {
		return db().get_all<GhostReadMessage>(
			where(
				column<GhostReadMessage>(&GhostReadMessage::accountId) == accountId
				and column<GhostReadMessage>(&GhostReadMessage::peerId) == peerId),
			order_by(column<GhostReadMessage>(&GhostReadMessage::msgId)).asc());
	} catch (const std::exception &ex) {
		LOG(("Failed loadGhostReadForPeer: %1").arg(ex.what()));
		return {};
	}
}

void eraseGhostReadForPeer(TfId accountId, TfId peerId) {
	try {
		db().remove_all<GhostReadMessage>(
			where(
				column<GhostReadMessage>(&GhostReadMessage::accountId) == accountId
				and column<GhostReadMessage>(&GhostReadMessage::peerId) == peerId));
	} catch (const std::exception &ex) {
		LOG(("Failed eraseGhostReadForPeer: %1").arg(ex.what()));
	}
}

void eraseGhostReadUpTo(
		TfId accountId,
		TfId peerId,
		int msgId,
		TfId topicId) {
	try {
		if (topicId) {
			db().remove_all<GhostReadMessage>(
				where(
					column<GhostReadMessage>(&GhostReadMessage::accountId) == accountId
					and column<GhostReadMessage>(&GhostReadMessage::peerId) == peerId
					and column<GhostReadMessage>(&GhostReadMessage::topicId) == topicId
					and column<GhostReadMessage>(&GhostReadMessage::msgId) <= msgId));
			return;
		}
		db().remove_all<GhostReadMessage>(
			where(
				column<GhostReadMessage>(&GhostReadMessage::accountId) == accountId
				and column<GhostReadMessage>(&GhostReadMessage::peerId) == peerId
				and column<GhostReadMessage>(&GhostReadMessage::msgId) <= msgId));
	} catch (const std::exception &ex) {
		LOG(("Failed eraseGhostReadUpTo: %1").arg(ex.what()));
	}
}

void eraseGhostReadForAccount(TfId accountId) {
	try {
		db().remove_all<GhostReadMessage>(
			where(column<GhostReadMessage>(&GhostReadMessage::accountId) == accountId));
	} catch (const std::exception &ex) {
		LOG(("Failed eraseGhostReadForAccount: %1").arg(ex.what()));
	}
}

void purgeGhostReadBefore(int timestamp) {
	try {
		db().remove_all<GhostReadMessage>(
			where(column<GhostReadMessage>(&GhostReadMessage::readAt) < timestamp));
	} catch (const std::exception &ex) {
		LOG(("Failed purgeGhostReadBefore: %1").arg(ex.what()));
	}
}

}
