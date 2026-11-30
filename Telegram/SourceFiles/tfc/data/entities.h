// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include <string>

using TfId = long long;

class TfMessageBase
{
public:
	TfId fakeId;
	TfId userId;
	TfId dialogId;
	TfId groupedId;
	TfId peerId;
	TfId fromId;
	TfId topicId;
	int messageId;
	int date;
	int flags;
	int editDate;
	int views;
	/// Total reactions on the message; captured with the snapshot so the
	/// archive shows the real engagement instead of zero.
	int reactionsCount;
	int fwdFlags;
	TfId fwdFromId;
	std::string fwdName;
	int fwdDate;
	std::string fwdPostAuthor;
	std::string postAuthor;
	int replyFlags;
	int replyMessageId;
	TfId replyPeerId;
	int replyTopId;
	bool replyForumTopic;
	std::vector<char> replySerialized;
	std::vector<char> replyMarkupSerialized;
	int entityCreateDate;
	std::string text;
	std::vector<char> textEntities;
	std::string mediaPath;
	std::string hqThumbPath;
	int documentType;
	std::vector<char> documentSerialized;
	std::vector<char> thumbsSerialized;
	std::vector<char> documentAttributesSerialized;
	std::string mimeType;
	/// Cross-device stable merge key (sha256 hex of stable message fields).
	std::string contentHash;
};

class DeletedMessage : public TfMessageBase
{
};

class EditedMessage : public TfMessageBase
{
};

/// Bit of TfMessageBase::flags that marks a message sent by this account.
/// Kept in sync with TfMapper::mapItemFlagsToMTPFlags.
inline constexpr auto kTfMessageFlagOut = 0x2;

/// Bit of TfMessageBase::flags that marks a channel post.
/// Kept in sync with TfMapper::mapItemFlagsToMTPFlags.
inline constexpr auto kTfMessageFlagPost = 0x4000;

[[nodiscard]] inline bool TfMessageIsOut(int flags) {
	return (flags & kTfMessageFlagOut) != 0;
}

[[nodiscard]] inline bool TfMessageIsPost(int flags) {
	return (flags & kTfMessageFlagPost) != 0;
}

class DeletedDialog
{
public:
	TfId fakeId;
	TfId userId;
	TfId dialogId;
	TfId peerId;
	std::unique_ptr<int> folderId; // nullable
	int topMessage;
	int lastMessageDate;
	int flags;
	int entityCreateDate;
};

class RegexFilter
{
public:
	std::vector<char> id;
	std::string text;
	bool enabled;
	bool reversed;
	bool caseInsensitive;
	std::optional<TfId> dialogId; // nullable

	bool operator==(const RegexFilter &other) const {
		return id == other.id &&
			text == other.text &&
			caseInsensitive == other.caseInsensitive &&
			reversed == other.reversed &&
			dialogId == other.dialogId &&
			enabled == other.enabled;
	}
	[[nodiscard]] QJsonObject toJson() const {
		QJsonObject json;
		json["id"] = QString::fromUtf8(id.data());
		json["text"] = QString::fromStdString(text);
		json["enabled"] = enabled;
		json["reversed"] = reversed;
		json["caseInsensitive"] = caseInsensitive;
		if (dialogId.has_value()) {
			json["dialogId"] = dialogId.value();
		}
		return json;
	}
};

class RegexFilterGlobalExclusion
{
public:
	TfId fakeId;
	TfId dialogId;
	std::vector<char> filterId;

	bool operator==(const RegexFilterGlobalExclusion& other) const {
		return dialogId == other.dialogId && filterId == other.filterId;
	}
};

class SpyMessageRead
{
public:
	TfId fakeId;
	TfId userId;
	TfId dialogId;
	int messageId;
	int entityCreateDate;
};

class SpyMessageContentsRead
{
public:
	TfId fakeId;
	TfId userId;
	TfId dialogId;
	int messageId;
	int entityCreateDate;
};

class OnlineEvent
{
public:
	TfId fakeId = 0;
	TfId userId = 0;
	int timestamp = 0;
	int kind = 0;
	int onlineTill = 0;
	int manualLastSeen = 0;
};

class SpyTarget
{
public:
	TfId userId = 0;
	bool enabled = true;
	int since = 0;
};

class GhostReadMessage
{
public:
	TfId fakeId = 0;
	TfId accountId = 0; // session->userId().bare, never the overridden ghost id
	TfId peerId = 0;
	TfId topicId = 0;
	int msgId = 0;
	int readAt = 0;
	int flags = 0;
};
