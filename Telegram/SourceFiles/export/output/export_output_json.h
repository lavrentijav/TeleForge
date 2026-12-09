/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "export/output/export_output_abstract.h"
#include "export/output/export_output_file.h"
#include "export/export_settings.h"
#include "export/data/export_data_types.h"

#include <QtCore/QSaveFile>
#include <QtCore/QJsonArray>

namespace Export {
namespace Output {
namespace details {

struct JsonContext {
	using Type = bool;
	static constexpr auto kObject = Type(true);
	static constexpr auto kArray = Type(false);

	// Always fun to use std::vector<bool>.
	std::vector<Type> nesting;
};

} // namespace details

class JsonWriter : public AbstractWriter {
public:
	Format format() override {
		return Format::Json;
	}

	Result start(
		const Settings &settings,
		const Environment &environment,
		Stats *stats) override;

	Result writePersonal(const Data::PersonalInfo &data) override;

	Result writeUserpicsStart(const Data::UserpicsInfo &data) override;
	Result writeUserpicsSlice(const Data::UserpicsSlice &data) override;
	Result writeUserpicsEnd() override;

	Result writeStoriesStart(const Data::StoriesInfo &data) override;
	Result writeStoriesSlice(const Data::StoriesSlice &data) override;
	Result writeStoriesEnd() override;

	Result writeProfileMusicStart(const Data::ProfileMusicInfo &data) override;
	Result writeProfileMusicSlice(const Data::ProfileMusicSlice &data) override;
	Result writeProfileMusicEnd() override;

	Result writeContactsList(const Data::ContactsList &data) override;

	Result writeSessionsList(const Data::SessionsList &data) override;

	Result writeOtherData(const Data::File &data) override;

	Result writeDialogsStart(const Data::DialogsInfo &data) override;
	Result writeDialogStart(const Data::DialogInfo &data) override;
	Result writeDialogSlice(const Data::MessagesSlice &data) override;
	Result writeDialogEnd() override;
	Result writeDialogsEnd() override;

	Result finish() override;

	QString mainFilePath() override;

private:
	using Context = details::JsonContext;
	enum class DialogsMode {
		None,
		Chats,
		Left,
	};

	struct ChatEntry {
		Data::Utf8String name;
		Data::Utf8String type;
		QByteArray bareId;
		bool isLeft = false;
		QString relativePath;
		int messagesCount = 0;
		int32 lastMessageId = 0;
		std::optional<Data::HistoryPosition> historyPosition;
		bool complete = false;
		std::vector<QString> chunks;
		QJsonArray aliasChunks;
		int64 lastAliasId = 0;
	};

	[[nodiscard]] QByteArray pushNesting(Context::Type type);
	[[nodiscard]] QByteArray prepareObjectItemStart(const QByteArray &key);
	[[nodiscard]] QByteArray prepareArrayItemStart();
	[[nodiscard]] QByteArray popNesting();

	[[nodiscard]] QString mainFileRelativePath() const;
	[[nodiscard]] QString pathWithRelativePath(const QString &path) const;
	[[nodiscard]] std::unique_ptr<File> fileWithRelativePath(
		const QString &path) const;

	[[nodiscard]] Result writeSavedContacts(const Data::ContactsList &data);
	[[nodiscard]] Result writeFrequentContacts(const Data::ContactsList &data);

	[[nodiscard]] Result writeSessions(const Data::SessionsList &data);
	[[nodiscard]] Result writeWebSessions(const Data::SessionsList &data);

	[[nodiscard]] Result validateDialogsMode(bool isLeftChannel);
	[[nodiscard]] Result writeChatsStart(
		const QByteArray &listName,
		const QByteArray &about);
	[[nodiscard]] Result writeChatsEnd();

	[[nodiscard]] Result ensureChatChunk();
	[[nodiscard]] Result closeChatChunk();
	[[nodiscard]] Result flushChatBlock(QByteArray &block);
	[[nodiscard]] Result writeChatsIndex();
	[[nodiscard]] Result writeManifest();
	[[nodiscard]] Result writeChatInfo(const ChatEntry &entry);
	[[nodiscard]] Result writeChatAliases(const ChatEntry &entry);

	Settings _settings;
	Environment _environment;
	Stats *_stats = nullptr;

	// Stream for the account-level result.json.
	Context _context;
	bool _currentNestingHadItem = false;
	DialogsMode _dialogsMode = DialogsMode::None;
	std::unique_ptr<File> _output;

	// Stream for the current per-chat messages chunk.
	Context _chatContext;
	bool _chatHadItem = false;
	int _chatChunkIndex = 0;
	int _chatMessagesInChunk = 0;
	std::unique_ptr<QSaveFile> _chatOutput;
	int64 _chatChunkBytes = 0;
	QJsonArray _chunkAliases;

	ChatEntry _currentChat;
	std::vector<ChatEntry> _pendingChats;
	int _chatsTotal = 0;
	bool _chatsIndexWritten = false;

};

} // namespace Output
} // namespace Export
