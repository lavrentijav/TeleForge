#pragma once

#include "tfc/features/sync/teleforge_archive_connector.h"

#include <optional>
#include <string_view>
#include <variant>

namespace TeleForge::Cloud {

inline constexpr int kProfileArchiveVersion = 2;

struct ProfileSnapshot {
	std::string firstName, lastName, username;
};

struct ExactOnline {};
struct ExactOffline {
	std::uint64_t wasOnline = 0;
};

using ExactPresence = std::variant<ExactOnline, ExactOffline>;

// Something Telegram told us about a user that is worth keeping for later
// review: each kind says what peerId / refId / value mean. New kinds are only
// appended, so old rows stay readable; an unknown kind is rejected on read.
enum class FactKind : std::uint8_t {
	PhotoChanged = 1,  // refId = photo id; value empty when the photo was removed.
	About = 2,         // value = the bio text.
	Phone = 3,         // value = phone number as shown to us.
	EmojiStatus = 4,   // refId = custom emoji document id (0 = cleared).
	Birthday = 5,      // value = "day.month[.year]".
	Joined = 6,        // peerId = the chat or channel the user joined.
	Left = 7,          // peerId = the chat or channel the user left or was removed from.
	Reaction = 8,      // peerId = chat, refId = message id, value = the reaction.
	PollVote = 9,      // peerId = chat, refId = message id, value = chosen options.
	Forwarded = 10,    // peerId = chat, refId = message id, value = origin "peer:message".
	Pinned = 11,       // peerId = chat, refId = message id.
	Story = 12,        // refId = story id, value = caption.
	LastKind = 12,
};

struct ArchiveFact {
	FactKind kind = FactKind::About;
	std::uint64_t peerId = 0;
	std::uint64_t refId = 0;
	std::string value;  // At most 4096 bytes.
};

struct ProfileArchiveEvent {
	std::uint64_t accountId = 0;
	std::uint64_t userId = 0;
	std::uint64_t observedAt = 0; // Observer's Unix seconds, not a server status time.
	std::variant<ProfileSnapshot, ExactPresence, ArchiveFact> value;
};

// Use an opaque unique ID (e.g. Outbox::NewId) and retain the sealed row for retries.
[[nodiscard]] std::optional<OutboxEntry> SealProfileArchiveEvent(
	std::string_view key,
	std::string_view tenant,
	std::string id,
	const ProfileArchiveEvent &event);

struct OpenedProfileArchiveEvent {
	ProfileArchiveEvent event;
	std::vector<std::uint8_t> plaintext;
};

// Authenticates envelope metadata and validates the decoded account scope.
[[nodiscard]] std::optional<OpenedProfileArchiveEvent> OpenProfileArchiveEvent(
	std::string_view key,
	std::string_view tenant,
	std::uint64_t accountId,
	const OutboxEntry &row);

struct ProfileArchiveView {
	std::optional<ProfileArchiveEvent> profile;
	std::optional<ProfileArchiveEvent> presence;
	// Historical evidence, not a claim that the user is currently offline.
	std::optional<ProfileArchiveEvent> lastExactOffline;
	// Every fact about this user, oldest observation first (ties by row ID).
	std::vector<ProfileArchiveEvent> facts;
};

// Owns one snapshot for the duration of the call; skips message rows. Throws
// on invalid configuration, corrupt profile/presence rows or connector failure.
// Equal observation times use lexically greatest ID as a deterministic tie-break.
[[nodiscard]] ProfileArchiveView ReadProfileArchive(
	ArchiveConnector &connector,
	const std::string &tenant,
	std::string_view key,
	std::uint64_t accountId,
	std::uint64_t userId);

} // namespace TeleForge::Cloud
