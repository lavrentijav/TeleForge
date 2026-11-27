#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct sqlite3;

namespace TeleForge::Archive {

enum class DocKind : int {
	Edited = 1,    // A previous revision of an edited message.
	Deleted = 2,   // A deleted message we kept.
	Fact = 3,      // Text from a profile fact (bio, status...).
	Observed = 4,  // An ordinary message seen in a chat.
};

// One searchable text. The key is (accountId, kind, dialogId, messageId, date):
// adding the same key again replaces the text, so re-indexing is always safe.
struct SearchDoc {
	DocKind kind = DocKind::Deleted;
	std::int64_t accountId = 0;
	std::int64_t dialogId = 0;
	std::int64_t fromId = 0;
	std::int64_t messageId = 0;
	std::int64_t date = 0;
	std::string text;
};

struct SearchFilter {
	std::int64_t accountId = 0;  // Required: results never cross accounts.
	std::optional<std::int64_t> dialogId;
	std::optional<std::int64_t> fromId;
	std::optional<std::int64_t> dateFrom;  // Inclusive.
	std::optional<std::int64_t> dateTo;    // Inclusive.
	std::vector<DocKind> kinds;            // Empty = every kind.
};

struct SearchHit {
	DocKind kind = DocKind::Deleted;
	std::int64_t dialogId = 0;
	std::int64_t fromId = 0;
	std::int64_t messageId = 0;
	std::int64_t date = 0;
	std::string text;
	double score = 0.;  // BM25: smaller is a better match. 0 when browsing without a query.
};

// A document that still needs an embedding vector for some model.
struct VectorWork {
	std::int64_t docId = 0;
	std::string text;
};

// A full-text index kept in its own SQLite file, separate from the message
// tables, so rebuilding or deleting it never touches archived data. Words are
// normalized (case, ё, diacritics) and stemmed (Russian and English) on the way
// in and out, so "телефоны" finds "телефону"; the last typed word matches as a
// prefix. Needs SQLite built with FTS5. Synchronous and thread-confined.
class SearchIndex final {
public:
	// Opens or creates the index at path. Throws std::runtime_error on failure.
	explicit SearchIndex(std::string path);
	SearchIndex(const SearchIndex &) = delete;
	SearchIndex &operator=(const SearchIndex &) = delete;
	~SearchIndex();

	// False (and nothing stored) when the text has no searchable words.
	bool add(const SearchDoc &doc);
	// Removes every revision of that message; returns how many were removed.
	int remove(std::int64_t accountId, DocKind kind, std::int64_t dialogId, std::int64_t messageId);
	[[nodiscard]] std::int64_t count(std::int64_t accountId) const;

	// Small durable key/value state kept in the same file (0 when unset), e.g.
	// how far a source table has been indexed.
	[[nodiscard]] std::int64_t state(const std::string &key) const;
	void setState(const std::string &key, std::int64_t value);

	// All words of the query must match (a "quoted phrase" must match in order).
	// Best match first, ties newest first. An empty query lists by date, newest
	// first. User input is never interpreted as search syntax.
	[[nodiscard]] std::vector<SearchHit> search(
		std::string_view query,
		const SearchFilter &filter,
		int limit,
		int offset = 0) const;

	// Meaning-based search. Vectors come from an embedding model that the caller
	// runs (this class never loads a model); each document keeps one vector, tagged
	// with its model id, and only vectors of the same model and size are compared.
	// Documents (of any account) that have no vector for `model`, oldest first.
	[[nodiscard]] std::vector<VectorWork> docsWithoutVector(const std::string &model, int limit) const;
	// Stores a vector for a document (replacing any older one). Vectors are
	// normalized here. An unusable vector (empty, zero or not finite) clears the
	// stored one, so the document is retried later, and returns false.
	bool setVector(std::int64_t docId, const std::string &model, const std::vector<float> &values);
	// Word matches and meaning matches fused by rank (reciprocal rank fusion), so a
	// message found by both comes first and one found only by meaning is still
	// listed. Without a usable query vector this is the ordinary word search.
	// score is negated fused rank: smaller is better, like search().
	[[nodiscard]] std::vector<SearchHit> searchHybrid(
		std::string_view query,
		const std::vector<float> &queryVector,
		const std::string &model,
		const SearchFilter &filter,
		int limit) const;

private:
	sqlite3 *_db = nullptr;
};

// Reorders the first scores.size() hits by a reranker's relevance scores (higher
// is better, ties keep their order) and stores them as score = -relevance. The
// remaining hits stay after them untouched. Returns false and changes nothing
// when there are no scores or more scores than hits.
bool ApplyRerankScores(std::vector<SearchHit> &hits, const std::vector<float> &scores);

} // namespace TeleForge::Archive
