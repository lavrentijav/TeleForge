#pragma once

#include "tfc/data/entities.h"
#include "tfc/features/archive/archive_search.h"

#include "base/basic_types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace TeleForge::Archive::SearchService {

// The full-text index lives next to the main database, in its own file.
[[nodiscard]] std::string indexPath();

// Index a message that was just stored locally. Runs in the background and
// never throws; a failure only means the next catchUp() will pick it up.
// Edits are keyed by their edit time (each revision is its own document),
// deletions by the message date.
void indexEdited(const TfMessageBase &message);
void indexDeleted(const TfMessageBase &message);

// Indexes every stored row the index has not seen yet (rows written by sync or
// import land here). Blocking; run it on a worker. Safe to call repeatedly.
void catchUp();
void startCatchUp();

// Ids of deleted messages in one dialog that match the query, newest first.
// Throws when the index cannot be used, so callers can fall back.
[[nodiscard]] std::vector<std::int64_t> deletedMessageIds(
	TfId userId,
	TfId dialogId,
	const std::string &query,
	int limit = 1000);

// Computes the missing embedding vectors on the AI worker thread, a few
// documents at a time, so typing and the window never wait for the model. Does
// nothing while no real embedding model is configured (the hash fallback is not
// meaningful). Cheap to call often: bursts collapse into one run.
void startEmbedding();

// Hybrid search (words + meaning, then the reranker when one is configured) on
// the AI worker thread. The callback runs on the main thread. Without a model it
// is the ordinary word search. Failures give an empty list.
void searchAsync(
	std::string query,
	SearchFilter filter,
	int limit,
	Fn<void(std::vector<SearchHit>)> done);

void searchRegexAsync(
	std::string pattern,
	SearchFilter filter,
	int limit,
	Fn<void(std::vector<SearchHit>)> done);

// Searches everything the archive remembers about one account.
[[nodiscard]] std::vector<SearchHit> search(
	std::string_view query,
	const SearchFilter &filter,
	int limit,
	int offset = 0);

} // namespace TeleForge::Archive::SearchService
