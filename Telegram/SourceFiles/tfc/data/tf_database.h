// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include "tfc/data/entities.h"

#include <functional>

class TfDataSchemaVersion
{
public:
	int id;
	int version;
};

// Local-only immutable snapshot of the columns stored in the message tables.
// The source database already stores these fields as plaintext. This journal
// duplicates them in the same database; it is not an encrypted cloud outbox.
// The local bootstrap copies existing rows and tracks concurrent source writes.
// Repeated snapshots are possible, including for the live capture helpers.
// fakeId is the local source row id, userId is the capturing account id.
class MessageMutationJournal : public TfMessageBase {
public:
	TfId id = 0;
	std::string eventId;
	int kind = 0; // 1 = edited, 2 = deleted
};

namespace TfDatabase {

void initialize();

// Returns false if either the source insert or its journal insert fails.
bool addEditedMessage(const EditedMessage &message);
std::vector<EditedMessage> getEditedMessages(TfId userId, TfId dialogId, TfId messageId, TfId minId, TfId maxId, int totalLimit);
bool hasRevisions(TfId userId, TfId dialogId, TfId messageId);

bool addDeletedMessage(const DeletedMessage &message);

// Bumped on every stored deletion so callers can skip a rescan of the whole table.
[[nodiscard]] unsigned long long deletedMessagesRevision();
std::vector<DeletedMessage> getDeletedMessages(TfId userId, TfId dialogId, TfId topicId, TfId minId, TfId maxId, int totalLimit, const std::string &searchQuery = "");
// Export runs on a worker; never share the application's storage handle.
std::vector<DeletedMessage> readDeletedForExport(
	const std::string &databasePath, TfId userId, TfId dialogId, TfId topicId);
bool hasDeletedMessages(TfId userId, TfId dialogId, TfId topicId);

// Rows stored after a given local row id, oldest first, in pages. Returns the
// last row id seen (or `after` when there were none). Used to keep the search
// index complete, including rows that arrived through sync or import.
TfId forEachDeletedAfter(TfId after, const std::function<void(const TfMessageBase &)> &each);
TfId forEachEditedAfter(TfId after, const std::function<void(const TfMessageBase &)> &each);

std::vector<RegexFilter> getAllRegexFilters();
RegexFilter getById(std::vector<char> id);
std::vector<RegexFilter> getShared();
std::vector<RegexFilter> getByDialogId(TfId dialogId);
std::vector<RegexFilterGlobalExclusion> getAllFiltersExclusions();
std::vector<RegexFilter> getExcludedByDialogId(TfId dialogId);

int getCount();


void addRegexFilter(const RegexFilter &filter);
void addRegexExclusion(const RegexFilterGlobalExclusion &exclusion);

void updateRegexFilter(const RegexFilter &filter);

void deleteFilter(const std::vector<char> &id);
void deleteExclusionsByFilterId(const std::vector<char> &id);
void deleteExclusion(TfId dialogId, std::vector<char> filterId);

void deleteAllFilters();
void deleteAllExclusions();

bool hasFilters();
bool hasPerDialogFilters();


void insertOnlineEvent(const OnlineEvent &event);
[[nodiscard]] std::vector<OnlineEvent> loadOnlineEventsForUser(TfId userId, int sinceTs);
[[nodiscard]] std::optional<int> manualLastSeenForUser(TfId userId);
void upsertSpyTarget(TfId userId, bool enabled);
[[nodiscard]] bool hasSpyTargetOverride(TfId userId);
[[nodiscard]] bool isSpyTargetEnabled(TfId userId);
void purgeOnlineEventsBefore(int timestamp);

void insertGhostReadBatch(const std::vector<GhostReadMessage> &rows);
[[nodiscard]] bool hasGhostRead(TfId accountId);
[[nodiscard]] std::vector<GhostReadMessage> loadGhostReadForAccount(TfId accountId);
[[nodiscard]] std::vector<GhostReadMessage> loadGhostReadForPeer(TfId accountId, TfId peerId);
void eraseGhostReadForPeer(TfId accountId, TfId peerId);
void eraseGhostReadUpTo(
	TfId accountId,
	TfId peerId,
	int msgId,
	TfId topicId = 0);
void eraseGhostReadForAccount(TfId accountId);
void purgeGhostReadBefore(int timestamp);

}
