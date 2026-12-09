#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace TeleForge::Storage {

struct SchemaVersionRecord {
	int singletonId = 1;
	int version = 0;
};

struct PersonalityCoreRecord {
	int singletonId = 1;
	double aggression = 5.;
	double brevity = 5.;
	double emojis = 5.;
	double toxicity = 5.;
	double creativity = 5.;
	std::string systemPrompt;
	std::string sourceDevice;
	int updatedAt = 0;
	std::string embeddingEndpointUrl;
	std::string embeddingModelId;
	std::string lmStudioBaseUrl;
	std::string chatModelPath;
	std::string chatModelId;
	std::string openAiApiKey;
	int chatContextMessages = 40;
	bool memorySyncEnabled = false;
	std::string rerankEndpointUrl;
	std::string rerankModelId;
	std::string rerankModelPath;
	bool autoSendEnabled = false;
	bool visionEnabled = false;
	bool toolsEnabled = false;
	// Cloud sync backend: 0 = Telegram sync chat, 1 = PostgreSQL, 2 = MySQL.
	int cloudBackend = 0;
	// Connection string (key=value tokens) shared by the PostgreSQL and MySQL
	// backends: host=.. port=.. dbname=.. user=.. password=..
	std::string pgConnString;
	// Informational PostgreSQL server version selected in the UI (e.g. "18").
	std::string pgVersion = "18";
	// Local *.gguf used for in-process embeddings; empty = auto-detect in models/.
	std::string embeddingModelPath;
	bool sshTunnelEnabled = false;
	std::string sshTunnelTarget;
	std::string sshTunnelIdentityFile;
};

/// Template row for chats without their own row in PerChatSettings.
inline constexpr long long kTeleForgeGlobalDefaultsPeerId = 0;

inline constexpr auto kSqliteTuning =
	"PRAGMA cache_size = -8192;"
	"PRAGMA mmap_size = 268435456;"
	"PRAGMA busy_timeout = 5000;";

struct PerChatSettingsRecord {
	long long peerId = 0;
	// AI auto-answer is a strictly per-chat, opt-in toggle: off by default.
	bool aiAnswer = false;
	bool webAccess = false;
	bool calendarAccess = false;
	bool pcAgent = false;
	bool memoryReadEnabled = true;
	bool memoryWriteEnabled = true;
	int globalMemoryTopK = 6;
	int chatMemoryTopK = 8;
	int userMemoryTopK = 3;
	int memoryAppendixTopK = 6;
	int recentSummaryLimit = 6;
	int stableFactsLimit = 8;
	double memoryDecayPerDay = 0.05;
	std::string directoryWhitelistJson = "[]";
	int maxMemoryBlockChars = 12000;
	int updatedAt = 0;
};

struct MemoryItemRecord {
	int id = 0;
	std::string scopeType;
	std::optional<long long> chatId;
	std::optional<long long> userId;
	std::optional<long long> sourcePeerId;
	std::optional<int> sourceMessageId;
	std::string title;
	std::string summary;
	std::string details;
	std::string factType;
	std::string tagsJson = "[]";
	double basePriority = 5.;
	double stabilityScore = 5.;
	int createdAt = 0;
	int updatedAt = 0;
	int lastAccessAt = 0;
	int accessCount = 0;
	bool manualPinned = false;
	bool manualHidden = false;
	int syncState = 0;
	std::string contentHash;
};

struct MemoryEmbeddingRecord {
	int memoryId = 0;
	std::string modelId;
	int dimensions = 0;
	std::vector<char> vectorBlob;
	int createdAt = 0;
	int updatedAt = 0;
};

/// Both memory tables in one snapshot: two queries instead of one per row.
struct MemoryState {
	std::vector<MemoryItemRecord> items;
	std::vector<MemoryEmbeddingRecord> embeddings;
};

struct MemorySyncEventRecord {
	int id = 0;
	std::string eventType;
	int memoryId = 0;
	std::string payload;
	std::string deviceId;
	int createdAt = 0;
	std::optional<int> dispatchedAt;
};

struct SyncArtifactRecord {
	int id = 0;
	std::string artifactType;
	std::string artifactName;
	std::string payload;
	std::string deviceId;
	int updatedAt = 0;
};

void initialize();

std::optional<PersonalityCoreRecord> loadPersonalityCore();
void upsertPersonalityCore(const PersonalityCoreRecord &record);

std::optional<PerChatSettingsRecord> loadPerChatSettings(long long peerId);
bool upsertPerChatSettings(const PerChatSettingsRecord &record);
[[nodiscard]] PerChatSettingsRecord effectivePerChatSettings(long long peerId);
void removePerChatSettings(long long peerId);
void ensureGlobalTeleForgeDefaultsRow();

/// Rows of chats with AI auto-answer enabled, newest first. The global
/// defaults row is not a chat and is never returned.
std::vector<PerChatSettingsRecord> listChatsWithAiEnabled();

std::vector<MemoryItemRecord> loadMemoryItems();
std::optional<MemoryItemRecord> loadMemoryItem(int id);
int upsertMemoryItem(const MemoryItemRecord &record);
void upsertMemoryEmbedding(const MemoryEmbeddingRecord &record);
std::optional<MemoryEmbeddingRecord> loadMemoryEmbedding(int memoryId);
[[nodiscard]] MemoryState loadMemoryState();
void enqueueMemorySyncEvent(const MemorySyncEventRecord &record);
std::vector<MemorySyncEventRecord> loadPendingMemorySyncEvents(int limit = 128);
void markMemorySyncEventDispatched(int id, int dispatchedAt);

std::vector<SyncArtifactRecord> loadSyncArtifacts(const std::string &artifactType);
void storeSyncArtifact(const SyncArtifactRecord &record);

[[nodiscard]] QString databasePath();

// A versioned queue journal belongs to one account. An empty snapshot clears it.
[[nodiscard]] bool saveExportQueue(
	std::int64_t accountId,
	const std::string &snapshot);
[[nodiscard]] std::optional<std::string> loadExportQueue(
	std::int64_t accountId);

[[nodiscard]] bool saveActiveExport(
	std::int64_t accountId,
	const std::string &folder,
	const std::string &snapshot);

struct ActiveExportRecord {
	std::string folder;
	std::string snapshot;
};

[[nodiscard]] std::optional<std::vector<ActiveExportRecord>> loadActiveExports(
	std::int64_t accountId);

} // namespace TeleForge::Storage
