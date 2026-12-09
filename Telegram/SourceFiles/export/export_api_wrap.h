/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "mtproto/mtproto_concurrent_sender.h"
#include "data/data_peer_id.h"

#include <map>
#include <deque>
#include <memory>
#include <utility>
#include <vector>
#include <QtCore/QByteArray>

namespace Export {
namespace Data {
struct File;
struct Chat;
struct Document;
struct FileLocation;
struct PersonalInfo;
struct UserpicsInfo;
struct UserpicsSlice;
struct StoriesInfo;
struct StoriesSlice;
struct ProfileMusicInfo;
struct ProfileMusicSlice;
struct ContactsList;
struct SessionsList;
struct DialogsInfo;
struct DialogInfo;
struct MessagesSlice;
struct Message;
struct Story;
struct FileOrigin;
} // namespace Data

namespace Output {
struct Result;
class Stats;
} // namespace Output

struct Settings;

class ApiWrap {
public:
	ApiWrap(
		base::weak_qptr<MTP::Instance> weak,
		Fn<void(FnMut<void()>)> runner);

	rpl::producer<MTP::Error> errors() const;
	rpl::producer<Output::Result> ioErrors() const;

	struct StartInfo {
		int userpicsCount = 0;
		int storiesCount = 0;
		int profileMusicCount = 0;
		int dialogsCount = 0;
	};
	void startExport(
		const Settings &settings,
		Output::Stats *stats,
		FnMut<void(StartInfo)> done);

	void requestDialogsList(
		Fn<bool(int count)> progress,
		FnMut<void(Data::DialogsInfo&&)> done);

	void requestPersonalInfo(FnMut<void(Data::PersonalInfo&&)> done);

	void requestOtherData(
		const QString &suggestedPath,
		FnMut<void(Data::File&&)> done);

	struct DownloadProgress {
		uint64 randomId = 0;
		QString path;
		int itemIndex = 0;
		int64 ready = 0;
		int64 total = 0;
		int messagesReceived = 0;
	};
	[[nodiscard]] std::vector<DownloadProgress> activeDownloads() const;
	void requestUserpics(
		FnMut<bool(Data::UserpicsInfo&&)> start,
		Fn<bool(DownloadProgress)> progress,
		Fn<bool(Data::UserpicsSlice&&)> slice,
		FnMut<void()> finish);

	void requestStories(
		FnMut<bool(Data::StoriesInfo&&)> start,
		Fn<bool(DownloadProgress)> progress,
		Fn<bool(Data::StoriesSlice&&)> slice,
		FnMut<void()> finish);

	void requestProfileMusic(
		FnMut<bool(Data::ProfileMusicInfo&&)> start,
		Fn<bool(DownloadProgress)> progress,
		Fn<bool(Data::ProfileMusicSlice&&)> slice,
		FnMut<void()> finish);

	void requestContacts(FnMut<void(Data::ContactsList&&)> done);

	void requestSessions(FnMut<void(Data::SessionsList&&)> done);

	void requestMessages(
		const Data::DialogInfo &info,
		FnMut<bool(const Data::DialogInfo &)> start,
		Fn<bool(DownloadProgress)> progress,
		Fn<bool(Data::MessagesSlice&&)> slice,
		FnMut<void()> done);

	void requestTopicMessages(
		PeerId peerId,
		MTPInputPeer inputPeer,
		int32 topicRootId,
		FnMut<bool(int count)> start,
		Fn<bool(DownloadProgress)> progress,
		Fn<bool(Data::MessagesSlice&&)> slice,
		FnMut<void()> done);

	void finishExport(FnMut<void()> done);
	void skipFile(uint64 randomId);
	void cancelExportFast();

	[[nodiscard]] int64 dedupBytesSaved() const {
		return _dedupBytesSaved;
	}

	[[nodiscard]] uint64 fileDedupSaved() const {
		return _dedupFilesSaved;
	}

	~ApiWrap();

private:
	class LoadedFileCache;
	struct StartProcess;
	struct ContactsProcess;
	struct UserpicsProcess;
	struct StoriesProcess;
	struct ProfileMusicProcess;
	struct OtherDataProcess;
	struct FileProcess;
	struct FileProgress;
	struct FilePolicy;
	struct MessageFileWork;
	struct ChatsProcess;
	struct LeftChannelsProcess;
	struct DialogsProcess;
	struct AbstractMessagesProcess;
	struct ChatProcess;
	struct TopicProcess;

	void startMainSession(FnMut<void()> done);
	void sendNextStartRequest();
	void requestUserpicsCount();
	void requestStoriesCount();
	void requestProfileMusicCount();
	void requestSplitRanges();
	void requestDialogsCount();
	void requestLeftChannelsCount();
	void finishStartProcess();

	void requestTopPeersSlice();

	void handleUserpicsSlice(const MTPphotos_Photos &result);
	void loadUserpicsFiles(Data::UserpicsSlice &&slice);
	void loadNextUserpic();
	bool loadUserpicProgress(FileProgress value);
	void loadUserpicDone(const QString &relativePath);
	void finishUserpicsSlice();
	void finishUserpics();

	void handleStoriesSlice(const MTPstories_Stories &result);
	void loadStoriesFiles(Data::StoriesSlice &&slice);
	void loadNextStory();
	bool loadStoryProgress(FileProgress value);
	void loadStoryDone(const QString &relativePath);
	bool loadStoryThumbProgress(FileProgress value);
	void loadStoryThumbDone(const QString &relativePath);
	void finishStoriesSlice();
	void finishStories();

	void handleProfileMusicSlice(const MTPusers_SavedMusic &result);
	void loadProfileMusicFiles(Data::ProfileMusicSlice &&slice);
	void loadNextProfileMusic();
	bool loadProfileMusicProgress(FileProgress value);
	void loadProfileMusicDone(const QString &relativePath);
	bool loadProfileMusicThumbProgress(FileProgress value);
	void loadProfileMusicThumbDone(const QString &relativePath);
	void finishProfileMusicSlice();
	void finishProfileMusic();

	void otherDataDone(const QString &relativePath);

	bool useOnlyLastSplit() const;

	void requestDialogsSlice();
	void appendDialogsSlice(Data::DialogsInfo &&info);
	void finishDialogsList();
	void requestSinglePeerDialog();
	mtpRequestId requestSinglePeerMigrated(const Data::DialogInfo &info);
	void appendSinglePeerDialogs(Data::DialogsInfo &&info);

	void requestLeftChannelsIfNeeded();
	void requestLeftChannelsList(
		Fn<bool(int count)> progress,
		FnMut<void(Data::DialogsInfo&&)> done);
	void requestLeftChannelsSliceGeneric(FnMut<void()> done);
	void requestLeftChannelsSlice();
	void appendLeftChannelsSlice(Data::DialogsInfo &&info);

	void appendChatsSlice(
		ChatsProcess &process,
		std::vector<Data::DialogInfo> &to,
		std::vector<Data::DialogInfo> &&from,
		int splitIndex);

	void requestMessagesCount(int localSplitIndex);
	void checkFirstMessageDate(int localSplitIndex, int count);
	void messagesCountLoaded(int localSplitIndex, int count);
	void requestMessagesSlice();
	void requestChatMessages(
		int splitIndex,
		int offsetId,
		int addOffset,
		int limit,
		FnMut<void(MTPmessages_Messages&&)> done);
	void skipChatProcess(const QString &reason);
	void skipTopicProcess(const QString &reason);
	void startMessagesSlice(Data::MessagesSlice &&slice);
	void resumeMessagesSlice();
	void hydrateMessageDone(
		bool topic,
		int index,
		int32 rawId,
		const MTPmessages_Messages &result);
	void requestTopicMessagesSlice();
	void requestTopicReplies(
		int offsetId,
		int addOffset,
		int limit,
		FnMut<void(MTPmessages_Messages&&)> done);
	void collectMessagesCustomEmoji(const Data::MessagesSlice &slice);
	void resolveCustomEmoji();
	void buildMessageFileWork(
		AbstractMessagesProcess &process,
		Data::Message &message);
	void loadNextMessageFile();
	[[nodiscard]] std::optional<QByteArray> getCustomEmoji(
		Data::Message &message,
		QByteArray &data);
	bool messageCustomEmojiReady(Data::Message &message);
	bool loadMessageFileProgress(int index, FileProgress value);
	void loadMessageFileDone(
		int index,
		Data::File *file,
		const QString &relativePath);
	bool loadMessageEmojiProgress(FileProgress progress);
	void loadMessageEmojiDone(uint64 id, const QString &relativePath);
	void finishMessagesSlice();
	void finishMessages();

	void loadTopicMessagesFiles(Data::MessagesSlice &&slice);
	void resolveTopicCustomEmoji();
	void loadNextTopicMessageFile();
	bool loadTopicMessageFileProgress(int index, FileProgress value);
	void loadTopicMessageFileDone(
		int index,
		Data::File *file,
		const QString &relativePath);
	bool loadTopicEmojiProgress(FileProgress progress);
	void loadCustomEmojiDone(uint64 id, const QString &relativePath);
	void finishTopicMessagesSlice();
	void finishTopicMessages();

	[[nodiscard]] Data::Message *currentFileMessage() const;
	[[nodiscard]] Data::FileOrigin currentFileMessageOrigin() const;

	bool processFileLoad(
		Data::File &file,
		const Data::FileOrigin &origin,
		Fn<bool(FileProgress)> progress,
		FnMut<void(QString)> done,
		const FilePolicy &policy);
	bool processFileLoad(
		Data::File &file,
		const Data::FileOrigin &origin,
		Fn<bool(FileProgress)> progress,
		FnMut<void(QString)> done,
		Data::Message *message = nullptr,
		Data::Story *story = nullptr);
	std::shared_ptr<FileProcess> prepareFileProcess(
		const Data::File &file,
		const Data::FileOrigin &origin);
	bool writePreloadedFile(
		Data::File &file,
		const Data::FileOrigin &origin);
	void loadFile(
		const Data::File &file,
		const Data::FileOrigin &origin,
		Fn<bool(FileProgress)> progress,
		FnMut<void(QString)> done);
	void loadFilePart(const std::shared_ptr<FileProcess> &process);
	void watchFileTimeout(const std::shared_ptr<FileProcess> &process, crl::time delay);
	void startDeferredFiles();
	void restartStalledProxy(int dcId);
	void filePartDone(
		const std::shared_ptr<FileProcess> &process,
		int64 offset,
		const MTPupload_File &result);
	void filePartFailed(
		const std::shared_ptr<FileProcess> &process,
		int64 offset,
		const MTP::Error &error);
	void filePartCancelPending(FileProcess &process);
	void filePartFinish(
		const std::shared_ptr<FileProcess> &process,
		const QString &relativePath);
	void filePartUnavailable(const std::shared_ptr<FileProcess> &process);
	[[nodiscard]] QString filePartMediaFolder() const;
	void filePartRetryReference(
		const std::shared_ptr<FileProcess> &process,
		int64 offset,
		Data::FileLocation location);
	void filePartRefreshReference(
		const std::shared_ptr<FileProcess> &process,
		int64 offset);
	void filePartExtractCustomEmojiReference(
		const std::shared_ptr<FileProcess> &process,
		int64 offset,
		uint64 customEmojiId,
		const QString &folder,
		const MTPVector<MTPDocument> &result);
	void filePartExtractRichReference(
		const std::shared_ptr<FileProcess> &process,
		int64 offset,
		const Data::FileOrigin &origin,
		const QString &folder,
		const MTPmessages_Messages &result);
	void filePartExtractReference(
		const std::shared_ptr<FileProcess> &process,
		int64 offset,
		const MTPmessages_Messages &result);
	void filePartExtractReference(
		const std::shared_ptr<FileProcess> &process,
		int64 offset,
		const MTPstories_Stories &result);

	template <typename Request>
	class RequestBuilder;

	template <typename Request>
	[[nodiscard]] auto mainRequest(Request &&request);

	template <typename Request>
	[[nodiscard]] auto splitRequest(int index, Request &&request);

	[[nodiscard]] auto fileRequest(
		const std::shared_ptr<FileProcess> &process,
		const Data::FileLocation &location,
		int64 offset);

	void error(const MTP::Error &error);
	void error(const QString &text);
	void ioError(const Output::Result &result);

	const base::weak_qptr<MTP::Instance> _instance;
	const Fn<void(FnMut<void()>)> _runner;
	MTP::ConcurrentSender _mtp;
	std::optional<uint64> _takeoutId;

	// Explicit one-chat exports read history with the same requests a regular
	// client uses, because takeout may answer with an empty history for peers
	// that are readable in the app.
	bool _plainMessages = false;

	std::optional<UserId> _selfId;
	Output::Stats *_stats = nullptr;

	std::unique_ptr<Settings> _settings;
	MTPInputUser _user = MTP_inputUserSelf();

	std::unique_ptr<StartProcess> _startProcess;
	std::unique_ptr<LoadedFileCache> _fileCache;
	std::unique_ptr<ContactsProcess> _contactsProcess;
	std::unique_ptr<UserpicsProcess> _userpicsProcess;
	std::unique_ptr<StoriesProcess> _storiesProcess;
	std::unique_ptr<ProfileMusicProcess> _profileMusicProcess;
	std::unique_ptr<OtherDataProcess> _otherDataProcess;
	std::vector<std::shared_ptr<FileProcess>> _fileProcesses;
	std::deque<std::shared_ptr<FileProcess>> _deferredFiles;
	std::map<int, crl::time> _proxyRestartAt;
	std::map<std::pair<uint64, uint64>, std::shared_ptr<FileProcess>>
		_activeFiles;

	// Relative paths claimed by downloads that are still in flight, so
	// concurrent files never write into the same path. Released once the file
	// is on disk, after which the usual exists() check takes over.
	base::flat_set<QString> _takenPaths;

	// SHA-256 -> relative path of the first stored copy. Used to keep a single
	// physical file for identical content that arrives under different
	// Telegram ids. Bounded by kContentIndexSize.
	std::map<QByteArray, QString> _contentPaths;
	std::deque<QByteArray> _contentOrder;
	uint64 _dedupFilesSaved = 0;
	int64 _dedupBytesSaved = 0;

	// While a download with attached waiters finishes, its completion callbacks
	// run one by one. Defer the slice finalization until all of them applied
	// their relative paths.
	int _fileFinishDepth = 0;
	bool _fileFinishPending = false;

	// Number of concurrent media downloads: adapts from a small warm-up up to
	// _fileProcessesMax as files complete successfully.
	int _fileProcessesMax = 32;
	int _fileProcessesLimit = 1;
	bool _fileProcessesAdaptive = true;
	std::unique_ptr<LeftChannelsProcess> _leftChannelsProcess;
	std::unique_ptr<DialogsProcess> _dialogsProcess;
	std::unique_ptr<ChatProcess> _chatProcess;
	std::unique_ptr<TopicProcess> _topicProcess;
	base::flat_set<uint64> _unresolvedCustomEmoji;
	base::flat_map<uint64, Data::Document> _resolvedCustomEmoji;
	QVector<MTPMessageRange> _splits;

	rpl::event_stream<MTP::Error> _errors;
	rpl::event_stream<Output::Result> _ioErrors;

};

} // namespace Export
