#include "tfc/features/teleforge/teleforge_memory.h"

#include "tfc/features/sync/teleforge_sync.h"
#include "tfc/features/teleforge/teleforge_ai_worker.h"
#include "tfc/features/teleforge/teleforge_core.h"
#include "tfc/features/teleforge/teleforge_embeddings.h"
#include "tfc/features/teleforge/teleforge_rerank.h"
#include "tfc/features/teleforge/teleforge_storage.h"
#include "tfc/features/teleforge/teleforge_vector_db.h"
#include "core/application.h"
#include "main/main_account.h"

#include "base/unixtime.h"

#include <algorithm>
#include <cmath>

#include <crl/crl.h>

#include <QtCore/QCryptographicHash>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QStringList>
#include <QtCore/QSysInfo>

namespace TeleForge {
namespace {

constexpr auto kEmbeddingTextMaxChars = 512;

[[nodiscard]] QString ScopeToString(MemoryScope scope) {
	switch (scope) {
	case MemoryScope::Global: return "global";
	case MemoryScope::Chat: return "chat";
	case MemoryScope::User: return "user";
	}
	return "global";
}

[[nodiscard]] MemoryScope ScopeFromString(const std::string &scope) {
	if (scope == "chat") {
		return MemoryScope::Chat;
	} else if (scope == "user") {
		return MemoryScope::User;
	}
	return MemoryScope::Global;
}

[[nodiscard]] QString CanonicalText(
		const QString &title,
		const QString &summary,
		const QString &details) {
	auto parts = QStringList();
	if (!title.trimmed().isEmpty()) {
		parts.push_back(title.trimmed());
	}
	if (!summary.trimmed().isEmpty()) {
		parts.push_back(summary.trimmed());
	}
	if (!details.trimmed().isEmpty()) {
		parts.push_back(details.trimmed());
	}
	return parts.join("\n");
}

[[nodiscard]] QString TruncateForEmbedding(QString text) {
	text = text.trimmed();
	return (text.size() <= kEmbeddingTextMaxChars)
		? text
		: text.left(kEmbeddingTextMaxChars);
}

// Embeddings only see the short fields: a full digest is expensive there and
// dilutes the vector, so `details` stays for the rerank pool and the prompt.
[[nodiscard]] QString EmbeddingText(
		const QString &title,
		const QString &summary) {
	return TruncateForEmbedding(CanonicalText(title, summary, QString()));
}

[[nodiscard]] QString MergeText(const QString &current, const QString &incoming) {
	if (current.trimmed().isEmpty()) {
		return incoming.trimmed();
	} else if (incoming.trimmed().isEmpty() || current.contains(incoming, Qt::CaseInsensitive)) {
		return current.trimmed();
	} else if (incoming.contains(current, Qt::CaseInsensitive)) {
		return incoming.trimmed();
	}
	return current.trimmed() + "\n" + incoming.trimmed();
}

[[nodiscard]] QString ComputeHash(const QString &text) {
	return QString::fromLatin1(
		QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256).toHex());
}

[[nodiscard]] int Now() {
	return base::unixtime::now();
}

[[nodiscard]] MemoryEntry FromRecord(const Storage::MemoryItemRecord &record) {
	return {
		.id = record.id,
		.scope = ScopeFromString(record.scopeType),
		.chatId = record.chatId,
		.userId = record.userId,
		.sourcePeerId = record.sourcePeerId,
		.sourceMessageId = record.sourceMessageId,
		.title = QString::fromStdString(record.title),
		.summary = QString::fromStdString(record.summary),
		.details = QString::fromStdString(record.details),
		.factType = QString::fromStdString(record.factType),
		.tagsJson = QString::fromStdString(record.tagsJson),
		.basePriority = record.basePriority,
		.stabilityScore = record.stabilityScore,
		.createdAt = record.createdAt,
		.updatedAt = record.updatedAt,
		.lastAccessAt = record.lastAccessAt,
		.accessCount = record.accessCount,
		.manualPinned = record.manualPinned,
		.manualHidden = record.manualHidden,
		.contentHash = QString::fromStdString(record.contentHash),
	};
}

[[nodiscard]] Storage::MemoryItemRecord ToRecord(
		const MemoryEntry &entry,
		std::optional<long long> sourcePeerId = std::nullopt,
		std::optional<int> sourceMessageId = std::nullopt) {
	return {
		.id = entry.id,
		.scopeType = ScopeToString(entry.scope).toStdString(),
		.chatId = entry.chatId,
		.userId = entry.userId,
		.sourcePeerId = sourcePeerId,
		.sourceMessageId = sourceMessageId,
		.title = entry.title.toStdString(),
		.summary = entry.summary.toStdString(),
		.details = entry.details.toStdString(),
		.factType = entry.factType.toStdString(),
		.tagsJson = entry.tagsJson.toStdString(),
		.basePriority = entry.basePriority,
		.stabilityScore = entry.stabilityScore,
		.createdAt = entry.createdAt,
		.updatedAt = entry.updatedAt,
		.lastAccessAt = entry.lastAccessAt,
		.accessCount = entry.accessCount,
		.manualPinned = entry.manualPinned,
		.manualHidden = entry.manualHidden,
		.syncState = 0,
		.contentHash = entry.contentHash.toStdString(),
	};
}

[[nodiscard]] bool SameScope(
		const Storage::MemoryItemRecord &record,
		MemoryScope scope,
		std::optional<long long> chatId,
		std::optional<long long> userId) {
	return ScopeFromString(record.scopeType) == scope
		&& record.chatId == chatId
		&& record.userId == userId
		&& !record.manualHidden;
}

[[nodiscard]] double AgeDecayPenalty(int updatedAt, double decayPerDay) {
	const auto ageSeconds = std::max(0, Now() - updatedAt);
	const auto ageDays = static_cast<double>(ageSeconds) / 86400.;
	return ageDays * decayPerDay;
}

[[nodiscard]] double ScopeBoost(MemoryScope scope) {
	switch (scope) {
	case MemoryScope::Global: return 0.04;
	case MemoryScope::Chat: return 0.025;
	case MemoryScope::User: return 0.015;
	}
	return 0.;
}

[[nodiscard]] double BuildEffectiveScore(
		double similarity,
		const MemoryEntry &entry,
		double decayPerDay) {
	const auto priority = std::clamp(entry.basePriority / 10., 0., 1.);
	const auto stability = std::clamp(entry.stabilityScore / 10., 0., 1.);
	const auto pinnedBoost = entry.manualPinned ? 0.30 : 0.0;
	const auto accessBoost = std::min(entry.accessCount, 10) * 0.015;
	return (similarity * 0.65)
		+ (priority * 0.20)
		+ (stability * 0.10)
		+ ScopeBoost(entry.scope)
		+ pinnedBoost
		+ accessBoost
		- AgeDecayPenalty(entry.updatedAt, decayPerDay);
}

void SortSnippetsByScore(std::vector<RetrievedMemorySnippet> &list) {
	std::sort(list.begin(), list.end(), [](const auto &left, const auto &right) {
		return left.effectiveScore > right.effectiveScore;
	});
}

[[nodiscard]] QHash<int, const std::vector<char>*> EmbeddingBlobs(
		const Storage::MemoryState &state) {
	auto result = QHash<int, const std::vector<char>*>();
	result.reserve(int(state.embeddings.size()));
	for (const auto &record : state.embeddings) {
		result.insert(record.memoryId, &record.vectorBlob);
	}
	return result;
}

[[nodiscard]] QHash<int, RetrievedMemorySnippet> SnippetScoresById(
		const std::vector<RetrievedMemorySnippet> &list) {
	auto result = QHash<int, RetrievedMemorySnippet>();
	result.reserve(int(list.size()));
	for (const auto &snippet : list) {
		result.insert(snippet.entry.id, snippet);
	}
	return result;
}

void ApplySnippetScores(
		std::vector<RetrievedMemorySnippet> &list,
		const QHash<int, RetrievedMemorySnippet> &scores) {
	for (auto &snippet : list) {
		const auto i = scores.constFind(snippet.entry.id);
		if (i != scores.cend()) {
			snippet.similarity = i->similarity;
			snippet.effectiveScore = i->effectiveScore;
		}
	}
	SortSnippetsByScore(list);
}

[[nodiscard]] QString BuildBlock(
		const QString &label,
		const std::vector<RetrievedMemorySnippet> &snippets,
		int stableFactsLimit,
		int recentSummaryLimit) {
	if (snippets.empty()) {
		return QString();
	}

	auto stableLines = QStringList();
	auto recentLines = QStringList();
	for (const auto &snippet : snippets) {
		const auto line = QString("- %1").arg(
			!snippet.entry.summary.trimmed().isEmpty()
				? snippet.entry.summary.trimmed()
				: snippet.entry.details.trimmed());
		if (snippet.entry.stabilityScore >= 7.0 && stableLines.size() < stableFactsLimit) {
			stableLines.push_back(line);
		} else if (recentLines.size() < recentSummaryLimit) {
			recentLines.push_back(line);
		}
	}

	auto block = QStringList();
	block.push_back(label + ":");
	if (!stableLines.isEmpty()) {
		block.push_back("Stable facts:");
		block.append(stableLines);
	}
	if (!recentLines.isEmpty()) {
		block.push_back("Recent summaries:");
		block.append(recentLines);
	}
	return block.join('\n');
}

void PersistEmbedding(int memoryId, const EmbeddingVector &embedding) {
	Storage::upsertMemoryEmbedding({
		.memoryId = memoryId,
		.modelId = embedding.modelId.toStdString(),
		.dimensions = static_cast<int>(embedding.values.size()),
		.vectorBlob = SerializeEmbedding(embedding.values),
		.createdAt = Now(),
		.updatedAt = Now(),
	});
}

void EnqueueSyncEvent(const QString &eventType, const MemoryEntry &entry) {
	auto payload = QJsonObject{
		{ "memoryId", entry.id },
		{ "scope", ScopeToString(entry.scope) },
		{ "chatId", entry.chatId.has_value() ? QJsonValue(*entry.chatId) : QJsonValue() },
		{ "userId", entry.userId.has_value() ? QJsonValue(*entry.userId) : QJsonValue() },
		{ "title", entry.title },
		{ "summary", entry.summary },
		{ "details", entry.details },
		{ "updatedAt", entry.updatedAt },
	};
	Storage::enqueueMemorySyncEvent({
		.eventType = eventType.toStdString(),
		.memoryId = entry.id,
		.payload = QJsonDocument(payload).toJson(QJsonDocument::Compact).toStdString(),
		.deviceId = QSysInfo::machineHostName().toStdString(),
		.createdAt = Now(),
	});
	const auto core = LoadPersonalityCore();
	if (core && core->memorySyncEnabled) {
		if (const auto session = Core::App().maybePrimarySession()) {
			TeleForge::Sync::scheduleUploadDebounced(session);
		}
	}
}

// A row ready to be written: everything the main thread still has to do.
struct MemoryWritePlan {
	Storage::MemoryItemRecord record;
	EmbeddingVector embedding;
	MemoryEntry entry;
	QString eventType;
};

[[nodiscard]] std::optional<MemoryWritePlan> PlanMemoryWrite(
		const MemoryUpsertRequest &request,
		const Storage::MemoryState &state,
		const Fn<bool()> &cancelled) {
	auto incoming = MemoryEntry();
	incoming.scope = request.scope;
	incoming.chatId = request.chatId;
	incoming.userId = request.userId;
	incoming.title = request.title.trimmed();
	incoming.summary = request.summary.trimmed();
	incoming.details = request.details.trimmed();
	incoming.factType = request.factType.trimmed();
	incoming.tagsJson = request.tagsJson.trimmed().isEmpty() ? "[]" : request.tagsJson.trimmed();
	incoming.basePriority = request.basePriority;
	incoming.stabilityScore = request.stabilityScore;
	incoming.createdAt = Now();
	incoming.updatedAt = Now();
	incoming.lastAccessAt = Now();
	incoming.accessCount = 1;
	incoming.manualPinned = request.manualPinned;

	const auto canonical = CanonicalText(incoming.title, incoming.summary, incoming.details);
	incoming.contentHash = ComputeHash(canonical);
	const auto queryEmbedding = BuildLocalEmbedding(
		EmbeddingText(incoming.title, incoming.summary));
	if (cancelled && cancelled()) {
		return std::nullopt;
	}

	const auto blobs = EmbeddingBlobs(state);
	auto bestSimilarity = -1.0;
	auto bestRecord = std::optional<const Storage::MemoryItemRecord*>();
	for (const auto &record : state.items) {
		if (!SameScope(record, request.scope, request.chatId, request.userId)) {
			continue;
		}
		const auto blob = blobs.constFind(record.id);
		if (blob == blobs.cend()) {
			continue;
		}
		const auto similarity = CosineSimilarity(
			queryEmbedding.values,
			DeserializeEmbedding(**blob));
		if (similarity > bestSimilarity) {
			bestSimilarity = similarity;
			bestRecord = &record;
		}
	}

	if (bestRecord && bestSimilarity >= kMemoryNearDuplicateMergeSimilarity) {
		auto merged = FromRecord(**bestRecord);
		merged.title = MergeText(merged.title, incoming.title);
		merged.summary = MergeText(merged.summary, incoming.summary);
		merged.details = MergeText(merged.details, incoming.details);
		merged.basePriority = std::max(merged.basePriority, incoming.basePriority);
		merged.stabilityScore = std::max(merged.stabilityScore, incoming.stabilityScore);
		merged.updatedAt = Now();
		merged.lastAccessAt = Now();
		merged.accessCount += 1;
		merged.manualPinned = merged.manualPinned || incoming.manualPinned;
		merged.contentHash = ComputeHash(
			CanonicalText(merged.title, merged.summary, merged.details));

		auto plan = MemoryWritePlan{
			.entry = merged,
			.eventType = QStringLiteral("merge"),
		};
		plan.record = ToRecord(merged, request.sourcePeerId, request.sourceMessageId);
		plan.embedding = BuildLocalEmbedding(
			EmbeddingText(merged.title, merged.summary));
		return plan;
	}

	auto plan = MemoryWritePlan{
		.entry = incoming,
		.eventType = QStringLiteral("create"),
	};
	plan.record = ToRecord(incoming, request.sourcePeerId, request.sourceMessageId);
	plan.embedding = queryEmbedding;
	return plan;
}

[[nodiscard]] MemoryEntry CommitMemoryWrite(MemoryWritePlan plan) {
	const auto id = Storage::upsertMemoryItem(plan.record);
	auto entry = std::move(plan.entry);
	if (!id) {
		return entry;
	}
	entry.id = id;
	PersistEmbedding(id, plan.embedding);
	EnqueueSyncEvent(plan.eventType, entry);
	VectorDb::facts().invalidate();
	return entry;
}

[[nodiscard]] std::optional<RetrievedMemoryContext> ComputeMemoryContext(
		const RetrievalRequest &request,
		Storage::MemoryState state,
		const Fn<bool()> &cancelled) {
	if (!request.settings.enabled) {
		return RetrievedMemoryContext();
	}
	if (cancelled && cancelled()) {
		return std::nullopt;
	}

	// The query arrives as a transcript digest; the retrieval builder keeps its
	// text, only the string handed to the embedding call is capped.
	const auto queryEmbedding = BuildLocalEmbedding(
		TruncateForEmbedding(request.queryText));
	auto global = std::vector<RetrievedMemorySnippet>();
	auto chat = std::vector<RetrievedMemorySnippet>();
	auto appendix = std::vector<RetrievedMemorySnippet>();
	auto userBuckets = QHash<long long, std::vector<RetrievedMemorySnippet>>();
	const auto blobs = EmbeddingBlobs(state);

	for (const auto &record : state.items) {
		if (record.manualHidden) {
			continue;
		}
		const auto blob = blobs.constFind(record.id);
		if (blob == blobs.cend()) {
			continue;
		}
		const auto entry = FromRecord(record);
		const auto similarity = CosineSimilarity(
			queryEmbedding.values,
			DeserializeEmbedding(**blob));
		auto snippet = RetrievedMemorySnippet{
			.entry = entry,
			.similarity = similarity,
			.effectiveScore = BuildEffectiveScore(
				similarity,
				entry,
				request.settings.decayPerDay),
		};
		if (entry.scope == MemoryScope::Global) {
			global.push_back(snippet);
		} else if (entry.scope == MemoryScope::Chat && entry.chatId == request.chatId) {
			chat.push_back(snippet);
		} else if (entry.scope == MemoryScope::User
			&& entry.userId.has_value()
			&& std::find(
				request.uniqueUserIds.begin(),
				request.uniqueUserIds.end(),
				*entry.userId) != request.uniqueUserIds.end()) {
			userBuckets[*entry.userId].push_back(snippet);
		}
		appendix.push_back(snippet);
	}

	for (auto *list : { &global, &chat, &appendix }) {
		SortSnippetsByScore(*list);
	}
	for (auto i = userBuckets.begin(); i != userBuckets.end(); ++i) {
		SortSnippetsByScore(i.value());
	}

	// One rerank for the whole candidate pool instead of one per bucket.
	if (!appendix.empty()
		&& RerankPoolOnWorker(
			appendix,
			request.queryText,
			request.settings.decayPerDay,
			cancelled)) {
		const auto byId = SnippetScoresById(appendix);
		for (auto *list : { &global, &chat }) {
			ApplySnippetScores(*list, byId);
		}
		for (auto &bucket : userBuckets) {
			ApplySnippetScores(bucket, byId);
		}
	} else if (cancelled && cancelled()) {
		return std::nullopt;
	}

	if (global.size() > static_cast<size_t>(request.settings.globalTopK)) {
		global.resize(request.settings.globalTopK);
	}
	if (chat.size() > static_cast<size_t>(request.settings.chatTopK)) {
		chat.resize(request.settings.chatTopK);
	}

	auto context = RetrievedMemoryContext();
	context.globalBlock = BuildBlock(
		"Global memory",
		global,
		request.settings.stableFactsLimit,
		request.settings.recentSummaryLimit);
	context.chatBlock = BuildBlock(
		"Chat memory",
		chat,
		request.settings.stableFactsLimit,
		request.settings.recentSummaryLimit);

	auto selectedIds = std::vector<int>();
	for (const auto &snippet : global) {
		selectedIds.push_back(snippet.entry.id);
	}
	for (const auto &snippet : chat) {
		selectedIds.push_back(snippet.entry.id);
	}

	for (const auto userId : request.uniqueUserIds) {
		auto list = userBuckets.value(userId);
		if (list.empty()) {
			continue;
		}
		if (list.size() > static_cast<size_t>(request.settings.userTopK)) {
			list.resize(request.settings.userTopK);
		}
		for (const auto &snippet : list) {
			selectedIds.push_back(snippet.entry.id);
		}
		context.firstMessageUserBlocks.insert(
			userId,
			BuildBlock(
				QString("User memory %1").arg(userId),
				list,
				request.settings.stableFactsLimit,
				request.settings.recentSummaryLimit));
	}

	for (const auto &snippet : global) {
		context.selected.push_back(snippet);
	}
	for (const auto &snippet : chat) {
		context.selected.push_back(snippet);
	}
	for (const auto userId : request.uniqueUserIds) {
		auto list = userBuckets.value(userId);
		if (list.empty()) {
			continue;
		}
		if (list.size() > static_cast<size_t>(request.settings.userTopK)) {
			list.resize(request.settings.userTopK);
		}
		context.selected.insert(context.selected.end(), list.begin(), list.end());
	}

	auto appendixFiltered = std::vector<RetrievedMemorySnippet>();
	for (const auto &snippet : appendix) {
		if (std::find(selectedIds.begin(), selectedIds.end(), snippet.entry.id) != selectedIds.end()) {
			continue;
		}
		appendixFiltered.push_back(snippet);
		if (appendixFiltered.size() >= static_cast<size_t>(request.settings.appendixTopK)) {
			break;
		}
	}
	context.appendixBlock = BuildBlock(
		"Additional relevant memory",
		appendixFiltered,
		request.settings.stableFactsLimit,
		request.settings.recentSummaryLimit);
	context.selected.insert(
		context.selected.end(),
		appendixFiltered.begin(),
		appendixFiltered.end());

	return context;
}

} // namespace

MemorySettings LoadMemorySettings(long long chatId) {
	const auto settingsRecord = Storage::effectivePerChatSettings(chatId);
	return {
		.enabled = settingsRecord.memoryReadEnabled,
		.writeEnabled = settingsRecord.memoryWriteEnabled,
		.aiAnswer = settingsRecord.aiAnswer,
		.globalTopK = settingsRecord.globalMemoryTopK,
		.chatTopK = settingsRecord.chatMemoryTopK,
		.userTopK = settingsRecord.userMemoryTopK,
		.appendixTopK = settingsRecord.memoryAppendixTopK,
		.recentSummaryLimit = settingsRecord.recentSummaryLimit,
		.stableFactsLimit = settingsRecord.stableFactsLimit,
		.decayPerDay = settingsRecord.memoryDecayPerDay,
		.maxMemoryBlockChars = settingsRecord.maxMemoryBlockChars,
	};
}

std::vector<MemoryEntry> ListMemories(
		std::optional<MemoryScope> scope,
		std::optional<long long> chatId,
		std::optional<long long> userId,
		bool includeHidden) {
	const auto records = Storage::loadMemoryItems();
	auto result = std::vector<MemoryEntry>();
	for (const auto &record : records) {
		const auto entry = FromRecord(record);
		if (!includeHidden && entry.manualHidden) {
			continue;
		}
		if (scope.has_value() && entry.scope != *scope) {
			continue;
		}
		if (chatId.has_value() && entry.chatId != chatId) {
			continue;
		}
		if (userId.has_value() && entry.userId != userId) {
			continue;
		}
		result.push_back(entry);
	}
	return result;
}

std::optional<MemoryEntry> GetMemory(int id) {
	if (const auto record = Storage::loadMemoryItem(id)) {
		return FromRecord(*record);
	}
	return std::nullopt;
}

MemoryEntry UpsertMemory(const MemoryUpsertRequest &request) {
	const auto state = Storage::loadMemoryState();
	auto plan = PlanMemoryWrite(request, state, {});
	if (!plan) {
		return MemoryEntry();
	}
	return CommitMemoryWrite(std::move(*plan));
}

bool UpdateMemory(const MemoryEntry &entry) {
	auto existing = Storage::loadMemoryItem(entry.id);
	if (!existing.has_value()) {
		return false;
	}
	auto updated = entry;
	updated.updatedAt = Now();
	updated.contentHash = ComputeHash(
		CanonicalText(updated.title, updated.summary, updated.details));
	const auto textChanged = (updated.contentHash
		!= QString::fromStdString(existing->contentHash));
	Storage::upsertMemoryItem(ToRecord(
		updated,
		existing->sourcePeerId,
		existing->sourceMessageId));
	// Pin, hide and touch only bump counters, but this used to re-embed the
	// entry every time: an unchanged fact ran a full native/HTTP embedding pass
	// on the UI thread, which froze typing and animations.
	if (textChanged) {
		PersistEmbedding(updated.id, BuildLocalEmbedding(
			EmbeddingText(updated.title, updated.summary)));
	}
	EnqueueSyncEvent("update", updated);
	VectorDb::facts().invalidate();
	return true;
}

bool HideMemory(int id, bool hidden) {
	auto existing = GetMemory(id);
	if (!existing.has_value()) {
		return false;
	}
	auto updated = *existing;
	updated.manualHidden = hidden;
	return UpdateMemory(updated);
}

void TouchMemory(int id) {
	auto existing = GetMemory(id);
	if (!existing.has_value()) {
		return;
	}
	auto updated = *existing;
	updated.lastAccessAt = Now();
	updated.updatedAt = Now();
	updated.accessCount += 1;
	UpdateMemory(updated);
}

RetrievedMemoryContext BuildMemoryContext(const RetrievalRequest &request) {
	auto state = request.settings.enabled
		? Storage::loadMemoryState()
		: Storage::MemoryState();
	return ComputeMemoryContext(request, std::move(state), {}).value_or(
		RetrievedMemoryContext());
}

bool RerankPoolOnWorker(
		std::vector<RetrievedMemorySnippet> &list,
		const QString &query,
		double decayPerDay,
		Fn<bool()> cancelled) {
	if (list.empty()) {
		return true;
	}
	auto cfg = CurrentRerankConfig();
	if (cfg.endpointUrl.trimmed().isEmpty()
		&& cfg.apiKind != RerankApiKind::NativeEmbeddings) {
		return true;
	}
	if (cfg.modelPath.trimmed().isEmpty()) {
		cfg.modelPath = DefaultTeleForgeRerankGgufPath();
	}
	// Reranking is the expensive part (one llama_decode per document with the
	// native provider), and every bucket keeps at most 8 rows afterwards.
	constexpr auto kPool = size_t(kMaxEmbeddingBatchDocuments);
	SortSnippetsByScore(list);
	const auto n = std::min(kPool, list.size());
	auto texts = QStringList();
	texts.reserve(int(n));
	for (auto i = size_t(0); i != n; ++i) {
		texts.push_back(CanonicalText(
			list[i].entry.title,
			list[i].entry.summary,
			list[i].entry.details));
	}
	if (cancelled && cancelled()) {
		return false;
	}
	// HttpRerankScores blocks on its own nested event loop and is already batch
	// shaped, so it runs right here instead of on a nested crl::async.
	const auto scores = HttpRerankScores(query, texts, cfg);
	if (cancelled && cancelled()) {
		return false;
	}
	if (!scores || scores->size() != n) {
		return false;
	}
	for (auto i = size_t(0); i != n; ++i) {
		const auto sim = std::clamp((*scores)[i], 0.f, 1.f);
		list[i].similarity = sim;
		list[i].effectiveScore = BuildEffectiveScore(
			sim,
			list[i].entry,
			decayPerDay);
	}
	SortSnippetsByScore(list);
	return true;
}

void BuildMemoryContextAsync(
		RetrievalRequest request,
		Fn<void(RetrievedMemoryContext)> onReady) {
	auto state = request.settings.enabled
		? Storage::loadMemoryState()
		: Storage::MemoryState();
	const auto key = Ai::ContextKey(request.chatId);
	Ai::Worker::Instance().PostCoalesced(
		key,
		[request = std::move(request),
			state = std::move(state),
			onReady = std::move(onReady)](Ai::TaskId id) mutable {
			auto context = ComputeMemoryContext(request, std::move(state), [id] {
				return Ai::Worker::Instance().Cancelled(id);
			});
			if (!context) {
				return;
			}
			crl::on_main(&Ai::Worker::Instance(), [
				onReady = std::move(onReady),
				context = std::move(*context)
			]() mutable {
				if (onReady) {
					onReady(std::move(context));
				}
			});
		});
}

void UpsertMemoryAsync(
		MemoryUpsertRequest request,
		Fn<void(MemoryEntry)> onDone) {
	auto state = Storage::loadMemoryState();
	Ai::Worker::Instance().Post(
		[request = std::move(request),
			state = std::move(state),
			onDone = std::move(onDone)](Ai::TaskId id) mutable {
			auto plan = PlanMemoryWrite(request, state, [id] {
				return Ai::Worker::Instance().Cancelled(id);
			});
			if (!plan) {
				return;
			}
			crl::on_main(&Ai::Worker::Instance(), [
				plan = std::move(*plan),
				onDone = std::move(onDone)
			]() mutable {
				auto entry = CommitMemoryWrite(std::move(plan));
				if (onDone) {
					onDone(std::move(entry));
				}
			});
		});
}

} // namespace TeleForge
