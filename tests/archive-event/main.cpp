#include "tfc/features/sync/teleforge_archive_event.h"

#include <cstdlib>
#include <iostream>
#include <limits>

using namespace TeleForge::Cloud;

void Check(bool value) {
	if (!value) {
		std::cerr << "archive event test failed\n";
		std::exit(1);
	}
}

struct Message : ArchiveSnapshot {
	std::int64_t dialogId = 0;
	std::int32_t messageId = 0, editDate = 0;
	std::string text;
	std::vector<char> textEntities;
};

void TestFullSnapshot() {
	Message m;
	m.userId = 42; m.dialogId = -55; m.messageId = 7; m.editDate = -3;
	m.fakeId = -1; m.groupedId = 2; m.peerId = 3; m.fromId = 4; m.topicId = 5;
	m.date = 6; m.flags = -7; m.views = 8; m.reactionsCount = 9; m.fwdFlags = 10;
	m.fwdFromId = 11; m.fwdName = std::string("x\0y", 3); m.fwdDate = 12;
	m.fwdPostAuthor = "forward"; m.postAuthor = "author"; m.replyFlags = 13;
	m.replyMessageId = 14; m.replyPeerId = 15; m.replyTopId = 16; m.replyForumTopic = true;
	m.replySerialized = { 0, 255 }; m.replyMarkupSerialized = { 1, 254 };
	m.entityCreateDate = 17; m.text = "message"; m.textEntities = { 0, char(-1) };
	m.mediaPath = "media"; m.hqThumbPath = "thumb"; m.documentType = 18;
	m.documentSerialized = { 2 }; m.thumbsSerialized = { 3 };
	m.documentAttributesSerialized = { 4 }; m.mimeType = "mime"; m.contentHash = "hash";
	for (const auto kind : { ArchiveEventKind::EditedMessage, ArchiveEventKind::DeletedMessage }) {
		const auto event = MakeArchiveEvent(kind, 42, m);
		const auto encoded = EncodeArchiveEvent(event);
		Check(encoded && (*encoded)[4] == 2);
		const auto decoded = DecodeArchiveEvent(*encoded);
		Check(decoded && EncodeArchiveEvent(*decoded) == encoded);
		Message restored;
		restored.fakeId = 777;
		Check(!RestoreArchiveEvent(*decoded, 43, restored) && restored.fakeId == 777);
		Check(RestoreArchiveEvent(*decoded, 42, restored));
		Check(EncodeArchiveEvent(MakeArchiveEvent(kind, 42, restored)) == encoded);
#define CHECK_FIELD(name) Check(restored.name == m.name)
		CHECK_FIELD(fakeId); CHECK_FIELD(userId); CHECK_FIELD(dialogId); CHECK_FIELD(groupedId);
		CHECK_FIELD(peerId); CHECK_FIELD(fromId); CHECK_FIELD(topicId); CHECK_FIELD(messageId);
		CHECK_FIELD(date); CHECK_FIELD(flags); CHECK_FIELD(editDate); CHECK_FIELD(views);
		CHECK_FIELD(reactionsCount); CHECK_FIELD(fwdFlags); CHECK_FIELD(fwdFromId);
		CHECK_FIELD(fwdName); CHECK_FIELD(fwdDate); CHECK_FIELD(fwdPostAuthor); CHECK_FIELD(postAuthor);
		CHECK_FIELD(replyFlags); CHECK_FIELD(replyMessageId); CHECK_FIELD(replyPeerId);
		CHECK_FIELD(replyTopId); CHECK_FIELD(replyForumTopic); CHECK_FIELD(replySerialized);
		CHECK_FIELD(replyMarkupSerialized); CHECK_FIELD(entityCreateDate); CHECK_FIELD(text);
		CHECK_FIELD(textEntities); CHECK_FIELD(mediaPath); CHECK_FIELD(hqThumbPath);
		CHECK_FIELD(documentType); CHECK_FIELD(documentSerialized); CHECK_FIELD(thumbsSerialized);
		CHECK_FIELD(documentAttributesSerialized); CHECK_FIELD(mimeType); CHECK_FIELD(contentHash);
#undef CHECK_FIELD
		for (std::size_t i = 0; i < encoded->size(); ++i) {
			Check(!DecodeArchiveEvent({ encoded->begin(), encoded->begin() + i }));
		}
		auto bad = *encoded; bad.push_back(0); Check(!DecodeArchiveEvent(bad));
		bad = *encoded; bad[4] = 3; Check(!DecodeArchiveEvent(bad));
		bad = *encoded; bad[13] = 43; Check(!DecodeArchiveEvent(bad));
		bad = *encoded; bad[30] = 255; Check(!DecodeArchiveEvent(bad));
	}
	auto wrong = MakeArchiveEvent(ArchiveEventKind::EditedMessage, 43, m);
	Check(!EncodeArchiveEvent(wrong));
	wrong.accountId = 42;
	wrong.snapshot->contentHash.resize(16 * 1024 * 1024);
	Check(!EncodeArchiveEvent(wrong));
}

int main() {
	TestFullSnapshot();
	const std::vector<std::uint8_t> legacy = {
		'T', 'F', 'A', 'E', 1, 1,
		0, 0, 0, 0, 0, 0, 0, 42,
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x85,
		0, 0, 3, 0xdb, 0xff, 0xff, 0xff, 0xff,
		0, 0, 0, 3, 0, 0, 0, 3, 'a', 0, 'b', 0, 255, 1
	};
	const auto legacyDecoded = DecodeArchiveEvent(legacy);
	Check(legacyDecoded && EncodeArchiveEvent(*legacyDecoded) == legacy);
	ArchiveEvent event;
	event.kind = ArchiveEventKind::DeletedMessage;
	event.accountId = 42;
	event.dialogId = -123;
	event.messageId = 987;
	event.editDate = -1;
	event.text = std::string("a\0b", 3);
	event.textEntities = { 0, 255, 1 };
	const auto bytes = EncodeArchiveEvent(event);
	Check(bool(bytes));
	const auto decoded = DecodeArchiveEvent(*bytes);
	Check(bool(decoded));
	Check(decoded->kind == event.kind && decoded->accountId == event.accountId
		&& decoded->dialogId == event.dialogId && decoded->messageId == event.messageId
		&& decoded->editDate == event.editDate && decoded->text == event.text
		&& decoded->textEntities == event.textEntities);
	Check(EncodeArchiveEvent(*decoded) == bytes);
	Check(!decoded->snapshot);
	Message untouched; untouched.fakeId = 77;
	Check(!RestoreArchiveEvent(*decoded, 42, untouched) && untouched.fakeId == 77);
	for (std::size_t i = 0; i < bytes->size(); ++i) {
		Check(!DecodeArchiveEvent({ bytes->begin(), bytes->begin() + i }));
	}
	auto bad = *bytes;
	bad.push_back(0);
	Check(!DecodeArchiveEvent(bad));
	bad = *bytes; bad[4] = 3; Check(!DecodeArchiveEvent(bad));
	bad = *bytes; bad[5] = 0; Check(!DecodeArchiveEvent(bad));
	bad = *bytes; bad[30] = 255; Check(!DecodeArchiveEvent(bad));
	event.accountId = 0; Check(!EncodeArchiveEvent(event));
	event.accountId = 1; event.messageId = 0; Check(!EncodeArchiveEvent(event));
	event.messageId = 1; event.dialogId = 0; Check(!EncodeArchiveEvent(event));
	event.dialogId = std::numeric_limits<std::int64_t>::min();
	event.editDate = std::numeric_limits<std::int32_t>::min();
	event.text.clear(); event.textEntities.clear();
	const auto extreme = EncodeArchiveEvent(event);
	Check(bool(extreme));
	const auto restored = DecodeArchiveEvent(*extreme);
	Check(restored && restored->dialogId == event.dialogId && restored->editDate == event.editDate);
	event.text.resize(16 * 1024 * 1024 + 1);
	Check(!EncodeArchiveEvent(event));
}
