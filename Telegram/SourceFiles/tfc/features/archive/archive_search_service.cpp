#include "tfc/features/archive/archive_search_service.h"

#include "tfc/data/tf_database.h"
#include "tfc/features/teleforge/teleforge_ai_worker.h"
#include "tfc/features/teleforge/teleforge_embeddings.h"
#include "tfc/features/teleforge/teleforge_rerank.h"
#include "tfc/features/teleforge/teleforge_storage.h"
#include "logs.h"

#include <crl/crl_async.h>
#include <crl/crl_on_main.h>

#include <QtCore/QFileInfo>
#include <QtCore/QRegularExpression>

namespace TeleForge::Archive::SearchService {
namespace {

constexpr auto kEditedState = "edited_fake_id";
constexpr auto kDeletedState = "deleted_fake_id";
constexpr auto kEmbedKey = quint64(0x7466736561726368ULL);  // Collapses embedding runs.
constexpr auto kEmbedBatch = 8;
constexpr auto kEmbedChars = 1500;  // Longer texts are embedded by their start.
constexpr auto kRerankPool = 16;

SearchDoc MakeDoc(DocKind kind, const TfMessageBase &message) {
	auto doc = SearchDoc();
	doc.kind = kind;
	doc.accountId = std::int64_t(message.userId);
	doc.dialogId = std::int64_t(message.dialogId);
	doc.fromId = std::int64_t(message.fromId);
	doc.messageId = message.messageId;
	doc.date = (kind == DocKind::Edited) ? message.editDate : message.date;
	doc.text = message.text;
	return doc;
}

// The configured model, or null when only the hash fallback exists (its vectors
// carry no meaning, so they would only add noise to the search).
std::shared_ptr<IEmbeddingProvider> MeaningfulProvider() {
	auto provider = CurrentEmbeddingProvider();
	if (!provider || dynamic_cast<LocalHashEmbeddingProvider*>(provider.get())) {
		return nullptr;
	}
	return provider;
}

void EmbedBatch(Ai::TaskId id) {
	const auto provider = MeaningfulProvider();
	if (!provider) {
		return;
	}
	try {
		const auto model = provider->modelId().toStdString();
		if (model.empty()) {
			return;
		}
		auto index = SearchIndex(indexPath());
		const auto work = index.docsWithoutVector(model, kEmbedBatch);
		auto stored = 0;
		for (const auto &item : work) {
			if (Ai::Worker::Instance().Cancelled(id)) {
				return;
			}
			const auto vector = provider->embed(QString::fromUtf8(item.text.c_str()).left(kEmbedChars));
			if (!index.setVector(item.docId, model, vector.values)) {
				// The model is not ready or refused this text; stop instead of
				// retrying the same documents forever. The next trigger tries again.
				return;
			}
			++stored;
		}
		if (int(work.size()) == kEmbedBatch && stored == kEmbedBatch) {
			// More are waiting: queue the next small batch behind other AI tasks.
			Ai::Worker::Instance().PostCoalesced(kEmbedKey, EmbedBatch);
		}
	} catch (const std::exception &error) {
		LOG(("TeleForge search: embedding failed: %1").arg(QString::fromUtf8(error.what())));
	}
}

// Reorders the top of the list with the reranker when one is configured.
void Rerank(const std::string &query, std::vector<SearchHit> &hits) {
	auto config = CurrentRerankConfig();
	if (config.endpointUrl.trimmed().isEmpty() && config.apiKind != RerankApiKind::NativeEmbeddings) {
		return;
	}
	if (config.modelPath.trimmed().isEmpty()) {
		config.modelPath = DefaultTeleForgeRerankGgufPath();
	}
	const auto count = std::min(hits.size(), std::size_t(kRerankPool));
	auto texts = QStringList();
	for (auto i = std::size_t(0); i != count; ++i) {
		texts.push_back(QString::fromUtf8(hits[i].text.c_str()).left(kEmbedChars));
	}
	if (texts.isEmpty()) {
		return;
	}
	const auto scores = HttpRerankScores(QString::fromUtf8(query.c_str()), texts, config);
	if (scores && scores->size() == count) {
		(void)ApplyRerankScores(hits, *scores);
	}
}

void IndexInBackground(DocKind kind, const TfMessageBase &message) {
	crl::async([doc = MakeDoc(kind, message)] {
		try {
			SearchIndex(indexPath()).add(doc);
			startEmbedding();
		} catch (const std::exception &error) {
			LOG(("TeleForge search: could not index a message: %1").arg(QString::fromUtf8(error.what())));
		}
	});
}

} // namespace

std::string indexPath() {
	const auto dir = QFileInfo(TeleForge::Storage::databasePath()).absolutePath();
	return (dir + QStringLiteral("/teleforge_search.sqlite")).toUtf8().toStdString();
}

void indexEdited(const TfMessageBase &message) {
	IndexInBackground(DocKind::Edited, message);
}

void indexDeleted(const TfMessageBase &message) {
	IndexInBackground(DocKind::Deleted, message);
}

void catchUp() {
	try {
		auto index = SearchIndex(indexPath());
		const auto run = [&](const char *state, DocKind kind, auto &&iterate) {
			const auto after = TfId(index.state(state));
			const auto last = iterate(after, [&](const TfMessageBase &row) {
				index.add(MakeDoc(kind, row));
			});
			if (last > after) {
				index.setState(state, std::int64_t(last));
			}
		};
		run(kDeletedState, DocKind::Deleted, [](TfId after, const auto &each) {
			return TfDatabase::forEachDeletedAfter(after, each);
		});
		run(kEditedState, DocKind::Edited, [](TfId after, const auto &each) {
			return TfDatabase::forEachEditedAfter(after, each);
		});
	} catch (const std::exception &error) {
		LOG(("TeleForge search: catch-up failed: %1").arg(QString::fromUtf8(error.what())));
	}
}

void startCatchUp() {
	crl::async([] {
		catchUp();
		startEmbedding();
	});
}

void startEmbedding() {
	Ai::Worker::Instance().PostCoalesced(kEmbedKey, EmbedBatch);
}

void searchAsync(
		std::string query,
		SearchFilter filter,
		int limit,
		Fn<void(std::vector<SearchHit>)> done) {
	Ai::Worker::Instance().Post([=](Ai::TaskId) {
		auto hits = std::vector<SearchHit>();
		try {
			auto index = SearchIndex(indexPath());
			auto vector = std::vector<float>();
			auto model = std::string();
			if (!query.empty()) {
				if (const auto provider = MeaningfulProvider()) {
					model = provider->modelId().toStdString();
					vector = provider->embed(QString::fromUtf8(query.c_str())).values;
				}
			}
			const auto wanted = std::max(limit, kRerankPool);
			hits = index.searchHybrid(query, vector, model, filter, wanted);
			if (!query.empty()) {
				Rerank(query, hits);
			}
			if (int(hits.size()) > limit) {
				hits.resize(std::size_t(std::max(limit, 0)));
			}
		} catch (const std::exception &error) {
			LOG(("TeleForge search: search failed: %1").arg(QString::fromUtf8(error.what())));
			hits.clear();
		}
		crl::on_main([done, hits = std::move(hits)]() mutable {
			if (done) {
				done(std::move(hits));
			}
		});
	});
}

void searchRegexAsync(
		std::string pattern,
		SearchFilter filter,
		int limit,
		Fn<void(std::vector<SearchHit>)> done) {
	crl::async([=] {
		auto hits = std::vector<SearchHit>();
		try {
			const auto expression = QRegularExpression(QString::fromStdString(pattern),
				QRegularExpression::UseUnicodePropertiesOption);
			if (expression.isValid() && limit > 0) {
				auto index = SearchIndex(indexPath());
				constexpr auto kPageSize = 100;
				for (auto offset = 0; int(hits.size()) < limit; offset += kPageSize) {
					auto page = index.search({}, filter, kPageSize, offset);
					for (auto &hit : page) {
						if (expression.match(QString::fromStdString(hit.text)).hasMatch()) {
							hits.push_back(std::move(hit));
							if (int(hits.size()) == limit) break;
						}
					}
					if (page.size() < kPageSize) break;
				}
			}
		} catch (const std::exception &error) {
			LOG(("TeleForge search: regex search failed: %1").arg(QString::fromUtf8(error.what())));
			hits.clear();
		}
		crl::on_main([done, hits = std::move(hits)]() mutable {
			if (done) done(std::move(hits));
		});
	});
}

std::vector<std::int64_t> deletedMessageIds(
		TfId userId,
		TfId dialogId,
		const std::string &query,
		int limit) {
	auto filter = SearchFilter();
	filter.accountId = std::int64_t(userId);
	filter.dialogId = std::int64_t(dialogId);
	filter.kinds = { DocKind::Deleted };
	auto result = std::vector<std::int64_t>();
	for (const auto &hit : SearchIndex(indexPath()).search(query, filter, limit)) {
		result.push_back(hit.messageId);
	}
	return result;
}

std::vector<SearchHit> search(
		std::string_view query,
		const SearchFilter &filter,
		int limit,
		int offset) {
	return SearchIndex(indexPath()).search(query, filter, limit, offset);
}

} // namespace TeleForge::Archive::SearchService
