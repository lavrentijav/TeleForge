#include "tfc/features/archive/archive_search.h"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace TeleForge::Archive;

#define Require(cond) do { if (!(cond)) throw std::runtime_error( \
	std::string("assertion failed at line ") + std::to_string(__LINE__) + ": " #cond); } while (0)

namespace {

SearchDoc Doc(DocKind kind, std::int64_t dialog, std::int64_t message, std::int64_t date,
		std::string text, std::int64_t from = 7, std::int64_t account = 42) {
	SearchDoc doc;
	doc.kind = kind; doc.accountId = account; doc.dialogId = dialog; doc.fromId = from;
	doc.messageId = message; doc.date = date; doc.text = std::move(text);
	return doc;
}

SearchFilter For(std::int64_t account = 42) {
	SearchFilter filter;
	filter.accountId = account;
	return filter;
}

std::vector<std::int64_t> Ids(const std::vector<SearchHit> &hits) {
	std::vector<std::int64_t> ids;
	for (const auto &hit : hits) ids.push_back(hit.messageId);
	return ids;
}

} // namespace

int main() {
	const auto dir = std::filesystem::temp_directory_path() / "teleforge-archive-search-test";
	std::filesystem::remove_all(dir);
	std::filesystem::create_directory(dir);
	try {
		const auto path = (dir / "search.sqlite").string();
		{
			SearchIndex index(path);
			Require(index.add(Doc(DocKind::Deleted, 100, 1, 1000, "Позвони мне по телефону завтра утром")));
			Require(index.add(Doc(DocKind::Edited, 100, 2, 2000, "Новые телефоны уже в магазине, телефоны телефоны")));
			Require(index.add(Doc(DocKind::Deleted, 200, 3, 3000, "Встретимся у ёлки", 8)));
			Require(index.add(Doc(DocKind::Fact, 0, 4, 4000, "Bio: I sell used phones", 8)));
			Require(index.add(Doc(DocKind::Deleted, 100, 5, 5000, "чужой аккаунт", 7, 99)));
			Require(index.count(42) == 4 && index.count(99) == 1);

			// Morphology: any form of the word finds any other form.
			Require(Ids(index.search("телефон", For(), 10)).size() == 2);
			Require(Ids(index.search("ТЕЛЕФОНАМИ", For(), 10)).size() == 2);
			// Cyrillic ё/е.
			Require(Ids(index.search("елка", For(), 10)) == std::vector<std::int64_t>{3});
			Require(Ids(index.search("ЁЛКУ", For(), 10)) == std::vector<std::int64_t>{3});
			// Latin words work too, with plurals.
			Require(Ids(index.search("phone", For(), 10)) == std::vector<std::int64_t>{4});
			// Typing a partial last word still finds it.
			Require(Ids(index.search("позв", For(), 10)) == std::vector<std::int64_t>{1});
			// All words must match.
			Require(Ids(index.search("телефон завтра", For(), 10)) == std::vector<std::int64_t>{1});
			Require(index.search("телефон ёлка", For(), 10).empty());
			// A quoted phrase must match in order.
			Require(Ids(index.search("\"по телефону завтра\"", For(), 10)) == std::vector<std::int64_t>{1});
			Require(index.search("\"завтра по телефону\"", For(), 10).empty());

			// Ranking: the document that is mostly about the word wins over a passing mention.
			const auto ranked = index.search("телефон", For(), 10);
			Require(ranked.size() == 2 && ranked[0].messageId == 2 && ranked[1].messageId == 1);
			Require(ranked[0].text.find("магазине") != std::string::npos && ranked[0].score <= ranked[1].score);

			// Filters.
			auto filter = For();
			filter.dialogId = 100;
			Require(index.search("телефон", filter, 10).size() == 2);
			filter.dialogId = 200;
			Require(index.search("телефон", filter, 10).empty());
			filter = For(); filter.fromId = 8;
			Require(Ids(index.search("", filter, 10)) == (std::vector<std::int64_t>{4, 3}));
			filter = For(); filter.dateFrom = 1500; filter.dateTo = 3500;
			Require(Ids(index.search("", filter, 10)) == (std::vector<std::int64_t>{3, 2}));
			filter = For(); filter.kinds = { DocKind::Deleted };
			Require(Ids(index.search("телефон", filter, 10)) == std::vector<std::int64_t>{1});
			// Other accounts never leak.
			Require(Ids(index.search("аккаунт", For(), 10)).empty());
			Require(Ids(index.search("аккаунт", For(99), 10)) == std::vector<std::int64_t>{5});

			// Empty query browses by date, newest first, with paging.
			Require(Ids(index.search("", For(), 10)) == (std::vector<std::int64_t>{4, 3, 2, 1}));
			Require(Ids(index.search("", For(), 2)) == (std::vector<std::int64_t>{4, 3}));
			Require(Ids(index.search("", For(), 2, 2)) == (std::vector<std::int64_t>{2, 1}));

			// Re-adding the same message and time replaces it; the index follows.
			Require(index.add(Doc(DocKind::Deleted, 100, 1, 1000, "Теперь про совсем другое")));
			Require(index.count(42) == 4);
			Require(Ids(index.search("телефон", For(), 10)) == std::vector<std::int64_t>{2});
			Require(Ids(index.search("другое", For(), 10)) == std::vector<std::int64_t>{1});

			// Hostile or odd input is just text, never an error.
			for (const auto *query : { "a\" OR b", "NEAR(a b)", "-x", "col:y", "\"", "(", "*", "AND", "''; DROP TABLE docs;--" }) {
				(void)index.search(query, For(), 10);
			}
			Require(index.count(42) == 4);

			// Removing a message removes it from search too.
			Require(index.remove(42, DocKind::Deleted, 200, 3) == 1);
			Require(index.search("елка", For(), 10).empty() && index.count(42) == 3);
			Require(index.remove(42, DocKind::Deleted, 200, 3) == 0);

			// Small durable key/value state, e.g. how far the source tables are indexed.
			Require(index.state("edited") == 0);
			index.setState("edited", 123456789012LL);
			Require(index.state("edited") == 123456789012LL && index.state("deleted") == 0);

			// Large text is fine; empty text is rejected.
			Require(index.add(Doc(DocKind::Edited, 300, 6, 6000, std::string(200000, 'x') + " редкое")));
			Require(Ids(index.search("редкое", For(), 10)) == std::vector<std::int64_t>{6});
			Require(!index.add(Doc(DocKind::Edited, 300, 7, 7000, "")));
			Require(!index.add(Doc(DocKind::Edited, 300, 8, 8000, "   ,,, ")));
		}
		{
			// Everything survives a reopen.
			SearchIndex index(path);
			Require(index.state("edited") == 123456789012LL);
			Require(index.count(42) == 4);
			Require(Ids(index.search("другое", For(), 10)) == std::vector<std::int64_t>{1});
		}
		{
			// Hybrid search: word matches and meaning (vector) matches are fused.
			SearchIndex index((dir / "hybrid.sqlite").string());
			Require(index.add(Doc(DocKind::Deleted, 1, 1, 100, "кошка спит на диване")));      // A
			Require(index.add(Doc(DocKind::Deleted, 1, 2, 200, "собака громко лает")));        // B
			Require(index.add(Doc(DocKind::Deleted, 1, 3, 300, "кошка")));                    // C
			Require(index.add(Doc(DocKind::Deleted, 2, 4, 400, "налоги и отчётность")));       // D
			Require(index.add(Doc(DocKind::Deleted, 1, 5, 500, "чужая кошка", 7, 99)));        // other account
			auto work = index.docsWithoutVector("m1", 10);
			Require(work.size() == 5 && !work[0].text.empty());
			const auto vectorOf = [&](std::int64_t message) -> std::vector<float> {
				switch (message) {
				case 1: return { 1.f, 0.f };    // A: the pet topic
				case 2: return { 0.9f, 0.1f };  // B: close to the pet topic, no shared word
				case 3: return { 0.f, 1.f };    // C: shares a word but is far in meaning
				case 4: return { 0.f, -1.f };   // D: unrelated
				default: return { 1.f, 0.f };
				}
			};
			// docsWithoutVector lists ids in insertion order; map them back by text.
			for (const auto &item : work) {
				std::int64_t message = 0;
				if (item.text.find("спит") != std::string::npos) message = 1;
				else if (item.text.find("лает") != std::string::npos) message = 2;
				else if (item.text == "кошка") message = 3;
				else if (item.text.find("налог") != std::string::npos) message = 4;
				else message = 5;
				index.setVector(item.docId, "m1", vectorOf(message));
			}
			Require(index.docsWithoutVector("m1", 10).empty());
			Require(index.docsWithoutVector("m2", 10).size() == 5);  // another model: nothing is embedded yet

			const std::vector<float> pets = { 1.f, 0.f };
			// "кошка" matches A and C by words; B is found only by meaning and beats C's weak match.
			auto hits = index.searchHybrid("кошка", pets, "m1", For(), 10);
			Require(Ids(hits).size() == 3);
			Require(hits[0].messageId == 1);                  // both signals agree
			Require(Ids(hits) == (std::vector<std::int64_t>{1, 2, 3}) || Ids(hits) == (std::vector<std::int64_t>{1, 3, 2}));
			bool hasB = false;
			for (const auto &hit : hits) hasB = hasB || hit.messageId == 2;
			Require(hasB);                                    // meaning-only match is present
			Require(hits[0].score <= hits[1].score && hits[1].score <= hits[2].score);
			// No word in common at all: meaning alone still finds the pet messages, best first.
			hits = index.searchHybrid("питомец", pets, "m1", For(), 10);
			Require(Ids(hits) == (std::vector<std::int64_t>{1, 2}));
			// Weak similarity is not a match (D is opposite, C is orthogonal).
			// Filters apply to the meaning side too.
			auto narrow = For(); narrow.dialogId = 2;
			Require(index.searchHybrid("питомец", pets, "m1", narrow, 10).empty());
			// A vector from another model, or of another size, is never compared.
			Require(index.searchHybrid("питомец", pets, "other", For(), 10).empty());
			Require(index.searchHybrid("питомец", { 1.f, 0.f, 0.f }, "m1", For(), 10).empty());
			// Accounts never mix.
			Require(Ids(index.searchHybrid("питомец", pets, "m1", For(99), 10)) == std::vector<std::int64_t>{5});
			// Without a query vector it is the ordinary word search.
			Require(Ids(index.searchHybrid("кошка", {}, "m1", For(), 10)) == Ids(index.search("кошка", For(), 10)));
			// A zero vector is rejected and leaves the document unembedded.
			index.setVector(work[0].docId, "m1", { 0.f, 0.f });
			Require(index.docsWithoutVector("m1", 10).size() == 1);
			index.setVector(work[0].docId, "m1", { 1.f, 0.f });
			// Changing a document's text drops its old vector; removing a document drops it too.
			Require(index.add(Doc(DocKind::Deleted, 1, 2, 200, "совсем другой текст")));
			Require(index.docsWithoutVector("m1", 10).size() == 1);
			Require(index.remove(42, DocKind::Deleted, 1, 3) == 1);
			Require(Ids(index.searchHybrid("питомец", pets, "m1", For(), 10)) == std::vector<std::int64_t>{1});
		}
		{
			// A reranker's scores reorder the top of the list and leave the tail alone.
			const auto hit = [](std::int64_t message) { SearchHit h; h.messageId = message; h.score = -0.1; return h; };
			auto hits = std::vector<SearchHit>{ hit(1), hit(2), hit(3), hit(4) };
			Require(ApplyRerankScores(hits, { 0.1f, 0.9f, 0.5f }));
			Require(Ids(hits) == (std::vector<std::int64_t>{ 2, 3, 1, 4 }));
			Require(hits[0].score == -double(0.9f) && hits[1].score == -double(0.5f) && hits[2].score == -double(0.1f));
			// Equal scores keep the incoming order.
			hits = { hit(1), hit(2), hit(3) };
			Require(ApplyRerankScores(hits, { 0.5f, 0.5f, 0.5f }));
			Require(Ids(hits) == (std::vector<std::int64_t>{ 1, 2, 3 }));
			// A score list that does not fit the hits is ignored entirely.
			hits = { hit(1), hit(2) };
			Require(!ApplyRerankScores(hits, { 0.1f, 0.2f, 0.3f }));
			Require(Ids(hits) == (std::vector<std::int64_t>{ 1, 2 }) && hits[0].score == -0.1);
			Require(!ApplyRerankScores(hits, {}));
		}
		std::filesystem::remove_all(dir);
	} catch (const std::exception &error) {
		std::cerr << error.what() << '\n';
		std::filesystem::remove_all(dir);
		return 1;
	}
}
