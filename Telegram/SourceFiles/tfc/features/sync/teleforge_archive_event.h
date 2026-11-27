#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace TeleForge::Cloud {

// A plaintext interchange record, not an outbox entry. Encrypt and authenticate
// the complete encoding before persisting or transmitting it.
enum class ArchiveEventKind : std::uint8_t {
	EditedMessage = 1,
	DeletedMessage = 2,
	ObservedMessage = 3, // Full v2 snapshot only.
};

// Fields added in v2. The account, dialog, message, edit date, text and
// entities remain in ArchiveEvent. fakeId is included for faithful snapshots;
// it must not be used as a cross-device database identity.
struct ArchiveSnapshot {
	std::int64_t fakeId = 0, userId = 0, groupedId = 0, peerId = 0, fromId = 0, topicId = 0;
	std::int32_t date = 0, flags = 0, views = 0, reactionsCount = 0, fwdFlags = 0;
	std::int64_t fwdFromId = 0;
	std::string fwdName;
	std::int32_t fwdDate = 0;
	std::string fwdPostAuthor, postAuthor;
	std::int32_t replyFlags = 0, replyMessageId = 0;
	std::int64_t replyPeerId = 0;
	std::int32_t replyTopId = 0;
	bool replyForumTopic = false;
	std::vector<std::uint8_t> replySerialized, replyMarkupSerialized;
	std::int32_t entityCreateDate = 0;
	std::string mediaPath, hqThumbPath;
	std::int32_t documentType = 0;
	std::vector<std::uint8_t> documentSerialized, thumbsSerialized, documentAttributesSerialized;
	std::string mimeType, contentHash;
};

struct ArchiveEvent {
	ArchiveEventKind kind = ArchiveEventKind::EditedMessage;
	std::uint64_t accountId = 0;
	std::int64_t dialogId = 0;
	std::int32_t messageId = 0;
	std::int32_t editDate = 0;
	std::string text;
	std::vector<std::uint8_t> textEntities;
	std::optional<ArchiveSnapshot> snapshot;
};

// Copies the complete TfMessageBase representation without requiring Qt here.
// A v1 event cannot be restored as a full message.
template <typename Message>
ArchiveEvent MakeArchiveEvent(ArchiveEventKind kind, std::uint64_t accountId, const Message &m) {
	ArchiveEvent e;
	e.kind = kind; e.accountId = accountId; e.dialogId = m.dialogId;
	e.messageId = m.messageId; e.editDate = m.editDate; e.text = m.text;
	e.textEntities.assign(m.textEntities.begin(), m.textEntities.end());
	auto &s = e.snapshot.emplace();
#define TF_ARCHIVE_SCALAR(name) s.name = m.name
#define TF_ARCHIVE_VECTOR(name) s.name.assign(m.name.begin(), m.name.end())
	TF_ARCHIVE_SCALAR(fakeId); TF_ARCHIVE_SCALAR(userId); TF_ARCHIVE_SCALAR(groupedId);
	TF_ARCHIVE_SCALAR(peerId); TF_ARCHIVE_SCALAR(fromId); TF_ARCHIVE_SCALAR(topicId);
	TF_ARCHIVE_SCALAR(date); TF_ARCHIVE_SCALAR(flags); TF_ARCHIVE_SCALAR(views);
	TF_ARCHIVE_SCALAR(reactionsCount); TF_ARCHIVE_SCALAR(fwdFlags); TF_ARCHIVE_SCALAR(fwdFromId);
	TF_ARCHIVE_SCALAR(fwdName); TF_ARCHIVE_SCALAR(fwdDate); TF_ARCHIVE_SCALAR(fwdPostAuthor);
	TF_ARCHIVE_SCALAR(postAuthor); TF_ARCHIVE_SCALAR(replyFlags); TF_ARCHIVE_SCALAR(replyMessageId);
	TF_ARCHIVE_SCALAR(replyPeerId); TF_ARCHIVE_SCALAR(replyTopId); TF_ARCHIVE_SCALAR(replyForumTopic);
	TF_ARCHIVE_VECTOR(replySerialized); TF_ARCHIVE_VECTOR(replyMarkupSerialized);
	TF_ARCHIVE_SCALAR(entityCreateDate); TF_ARCHIVE_SCALAR(mediaPath); TF_ARCHIVE_SCALAR(hqThumbPath);
	TF_ARCHIVE_SCALAR(documentType); TF_ARCHIVE_VECTOR(documentSerialized);
	TF_ARCHIVE_VECTOR(thumbsSerialized); TF_ARCHIVE_VECTOR(documentAttributesSerialized);
	TF_ARCHIVE_SCALAR(mimeType); TF_ARCHIVE_SCALAR(contentHash);
#undef TF_ARCHIVE_SCALAR
#undef TF_ARCHIVE_VECTOR
	return e;
}

template <typename Message>
bool RestoreArchiveEvent(const ArchiveEvent &e, std::uint64_t expectedAccount, Message &m) {
	if (!e.snapshot || !expectedAccount || e.accountId != expectedAccount
		|| e.snapshot->userId <= 0 || std::uint64_t(e.snapshot->userId) != expectedAccount) return false;
	const auto &s = *e.snapshot;
	m.dialogId = e.dialogId; m.messageId = e.messageId; m.editDate = e.editDate; m.text = e.text;
	m.textEntities.assign(e.textEntities.begin(), e.textEntities.end());
#define TF_ARCHIVE_SCALAR(name) m.name = s.name
#define TF_ARCHIVE_VECTOR(name) m.name.assign(s.name.begin(), s.name.end())
	TF_ARCHIVE_SCALAR(fakeId); TF_ARCHIVE_SCALAR(userId); TF_ARCHIVE_SCALAR(groupedId);
	TF_ARCHIVE_SCALAR(peerId); TF_ARCHIVE_SCALAR(fromId); TF_ARCHIVE_SCALAR(topicId);
	TF_ARCHIVE_SCALAR(date); TF_ARCHIVE_SCALAR(flags); TF_ARCHIVE_SCALAR(views);
	TF_ARCHIVE_SCALAR(reactionsCount); TF_ARCHIVE_SCALAR(fwdFlags); TF_ARCHIVE_SCALAR(fwdFromId);
	TF_ARCHIVE_SCALAR(fwdName); TF_ARCHIVE_SCALAR(fwdDate); TF_ARCHIVE_SCALAR(fwdPostAuthor);
	TF_ARCHIVE_SCALAR(postAuthor); TF_ARCHIVE_SCALAR(replyFlags); TF_ARCHIVE_SCALAR(replyMessageId);
	TF_ARCHIVE_SCALAR(replyPeerId); TF_ARCHIVE_SCALAR(replyTopId); TF_ARCHIVE_SCALAR(replyForumTopic);
	TF_ARCHIVE_VECTOR(replySerialized); TF_ARCHIVE_VECTOR(replyMarkupSerialized);
	TF_ARCHIVE_SCALAR(entityCreateDate); TF_ARCHIVE_SCALAR(mediaPath); TF_ARCHIVE_SCALAR(hqThumbPath);
	TF_ARCHIVE_SCALAR(documentType); TF_ARCHIVE_VECTOR(documentSerialized);
	TF_ARCHIVE_VECTOR(thumbsSerialized); TF_ARCHIVE_VECTOR(documentAttributesSerialized);
	TF_ARCHIVE_SCALAR(mimeType); TF_ARCHIVE_SCALAR(contentHash);
#undef TF_ARCHIVE_SCALAR
#undef TF_ARCHIVE_VECTOR
	return true;
}

// Version 1: magic, version, kind, big-endian account/dialog/message/edit
// identifiers, then two big-endian length-prefixed byte strings. This is a
// deliberately partial snapshot. Version 2 appends the complete snapshot fields
// in ArchiveSnapshot order, as big-endian integers and length-prefixed bytes.
// v2 requires accountId == userId. Combined variable data is limited to 16 MiB.
// Restore only after authentication, and never treat fakeId as a global key.
[[nodiscard]] std::optional<std::vector<std::uint8_t>> EncodeArchiveEvent(
	const ArchiveEvent &event);
[[nodiscard]] std::optional<ArchiveEvent> DecodeArchiveEvent(
	const std::vector<std::uint8_t> &bytes);

} // namespace TeleForge::Cloud
