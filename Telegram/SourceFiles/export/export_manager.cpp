/*
This file is part of the Telegram Desktop application
for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "export/export_manager.h"

#include "export/export_controller.h"
#include "export/view/export_view_panel_controller.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "core/application.h"

#include <limits>
#include "main/main_session.h"
#include "main/main_account.h"
#include "ui/layers/box_content.h"
#include "base/call_delayed.h"
#include "base/unixtime.h"
#include "export/output/export_output_abstract.h"
#include "tfc/features/teleforge/teleforge_storage.h"

#include <QtCore/QDataStream>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

namespace Export {
namespace {

constexpr auto kMaxQueuedExports = 64;
constexpr auto kStartNextDelay = crl::time(2000);

[[nodiscard]] uint64 InputPeerKey(const MTPInputPeer &peer) {
	const auto id = peer.match(
	[](const MTPDinputPeerUser &data) {
		return uint64(data.vuser_id().v);
	}, [](const MTPDinputPeerChat &data) {
		return uint64(data.vchat_id().v);
	}, [](const MTPDinputPeerChannel &data) {
		return uint64(data.vchannel_id().v);
	}, [](const auto &) {
		return uint64(0);
	});
	return (uint64(int(peer.type())) << 32) ^ id;
}

void WritePeer(QDataStream &stream, const MTPInputPeer &peer) {
	stream << quint32(peer.type());
	peer.match([&](const MTPDinputPeerUser &data) {
		stream << quint64(data.vuser_id().v) << quint64(data.vaccess_hash().v);
	}, [&](const MTPDinputPeerChat &data) {
		stream << quint64(data.vchat_id().v);
	}, [&](const MTPDinputPeerChannel &data) {
		stream << quint64(data.vchannel_id().v) << quint64(data.vaccess_hash().v);
	}, [](const auto &) {});
}

std::optional<MTPInputPeer> ReadPeer(QDataStream &stream) {
	quint32 type = 0;
	quint64 id = 0, hash = 0;
	stream >> type;
	switch (type) {
	case mtpc_inputPeerUser:
		stream >> id >> hash;
		return MTP_inputPeerUser(MTP_long(id), MTP_long(hash));
	case mtpc_inputPeerChat:
		stream >> id;
		return MTP_inputPeerChat(MTP_long(id));
	case mtpc_inputPeerChannel:
		stream >> id >> hash;
		return MTP_inputPeerChannel(MTP_long(id), MTP_long(hash));
	case mtpc_inputPeerSelf: return MTP_inputPeerSelf();
	case mtpc_inputPeerEmpty: return MTP_inputPeerEmpty();
	default: return std::nullopt;
	}
}

QJsonDocument ReadCheckpoint(const QFileInfo &entry, int64 maxBytes) {
	if (!entry.isFile() || entry.isSymLink() || entry.size() > maxBytes) {
		return {};
	}
	auto file = QFile(entry.filePath());
	if (!file.open(QIODevice::ReadOnly)) {
		return {};
	}
	const auto bytes = file.read(maxBytes + 1);
	return bytes.size() <= maxBytes ? QJsonDocument::fromJson(bytes) : QJsonDocument();
}

bool CheckChatCheckpoint(const QDir &chat, const QJsonObject &info) {
	constexpr auto kChunkLimit = 64 * 1024 * 1024;
	const auto status = info["status"].toString();
	const auto count = info["messages_count"].toInteger(-1);
	const auto chunks = info["messages_chunks"].toArray();
	if ((status != u"complete"_q && status != u"in_progress"_q)
		|| count < 0 || !info["messages_chunks"].isArray()
		|| chunks.size() != count / 5000 + (count % 5000 != 0)
		|| chat.entryList({ u"messages_*.json"_q }, QDir::Files | QDir::Hidden).size()
			!= chunks.size()) {
		return false;
	}
	auto previousId = int64(0);
	for (auto i = 0; i != chunks.size(); ++i) {
		const auto expected = u"messages_%1.json"_q.arg(i + 1, 4, 10, QChar('0'));
		if (chunks[i].toString() != expected) {
			return false;
		}
		const auto document = ReadCheckpoint(
			QFileInfo(chat.filePath(expected)), kChunkLimit);
		const auto list = document.array();
		const auto expectedCount = std::min(int64(5000), count - int64(i) * 5000);
		if (!document.isArray() || list.size() != expectedCount) {
			return false;
		}
		for (const auto &message : list) {
			const auto id = message.toObject()["id"].toInteger(-1);
			if (id <= previousId || id > std::numeric_limits<int32>::max()) {
				return false;
			}
			previousId = id;
		}
	}
	return !count || previousId == info["last_exported_message_id"].toInteger(-1);
}

std::optional<Settings> FindResumableExport(int64 accountId) {
	const auto jobs = TeleForge::Storage::loadActiveExports(accountId);
	if (!jobs) {
		return std::nullopt;
	}
	for (const auto &job : *jobs) {
		const auto snapshot = QJsonDocument::fromJson(
			QByteArray::fromStdString(job.snapshot)).object();
		const auto path = QString::fromStdString(job.folder);
		if (snapshot["version"].toInt() != 1 || !QDir::isAbsolutePath(path)
			|| snapshot["format"].toInt(-1) != int(Output::Format::Json)
			|| snapshot["topic_id"].toInt() || snapshot["zip"].toBool()
			|| snapshot["include_deleted"].toBool()) {
			continue;
		}
		const auto folder = QDir(path);
		const auto chats = QDir(folder.filePath(u"chats"_q));
		const auto chat = QDir(chats.filePath(u"chat_001"_q));
		if (folder.exists(u"manifest.json"_q)
			|| QFileInfo(chats.absolutePath()).isSymLink()
			|| QFileInfo(chat.absolutePath()).isSymLink()
			|| chats.entryList({ u"chat_*"_q }, QDir::Dirs).size() != 1) {
			continue;
		}
		const auto info = ReadCheckpoint(QFileInfo(chat.filePath(u"info.json"_q)),
			8 * 1024 * 1024).object();
		const auto position = info["history_position"].toObject();
		const auto after = position["raw_message_id"].toInt();
		const auto count = info["messages_count"].toInteger(-1);
		if (info["status"].toString() != u"in_progress"_q
			|| position["source"].toString() != u"chat"_q
			|| position["split"].toInt(-1) != 0
			|| after <= 0 || after == std::numeric_limits<int32>::max()
			|| info["last_exported_message_id"].toInt() != after
			|| count <= 0 || count > std::numeric_limits<int>::max() || count % 5000
			|| !CheckChatCheckpoint(chat, info)) {
			continue;
		}
		auto result = Settings();
		const auto peer = snapshot["peer"].toObject();
		const auto id = peer["id"].toString().toLongLong();
		bool hasHash = false;
		const auto hash = peer["access_hash"].toString().toULongLong(&hasHash);
		switch (uint32(peer["type"].toInt())) {
		case mtpc_inputPeerUser:
			if (id <= 0 || !hasHash) continue;
			result.singlePeer = MTP_inputPeerUser(MTP_long(id), MTP_long(hash));
			break;
		case mtpc_inputPeerChat:
			if (id <= 0) continue;
			result.singlePeer = MTP_inputPeerChat(MTP_long(id));
			break;
		case mtpc_inputPeerChannel:
			if (id <= 0 || !hasHash) continue;
			result.singlePeer = MTP_inputPeerChannel(MTP_long(id), MTP_long(hash));
			break;
		case mtpc_inputPeerSelf:
			result.singlePeer = MTP_inputPeerSelf();
			break;
		default: continue;
		}
		result.path = folder.absolutePath() + '/';
		result.format = Output::Format::Json;
		result.resumeAfterMessageId = after;
		result.resumeMessagesWritten = int(count);
		result.singlePeerFrom = snapshot["from"].toInt();
		result.singlePeerTill = snapshot["till"].toInt();
		result.media.types = MediaSettings::Types::from_raw(snapshot["media_types"].toInt());
		result.media.sizeLimit = snapshot["media_size_limit"].toInteger(-1);
		if (result.validate()) {
			return result;
		}
	}
	return std::nullopt;
}

} // namespace

Manager::Manager() = default;

Manager::~Manager() = default;

void Manager::start(not_null<PeerData*> peer) {
	start(&peer->session(), peer->input());
}

void Manager::startTopic(
		not_null<PeerData*> peer,
		MsgId topicRootId,
		const QString &topicTitle) {
	auto request = QueuedExport{
		.session = &peer->session(),
		.peer = peer->input(),
		.topicRootId = topicRootId,
		.topicPeerId = uint64(peer->id.value),
		.topicTitle = topicTitle,
	};
	if (_activeFinished && _queue.empty()) {
		_queueCompleted = 0;
		reset();
	}
	if (_controller) {
		enqueue(std::move(request));
	} else {
		startQueued(std::move(request));
	}
}

void Manager::start(
		not_null<Main::Session*> session,
		const MTPInputPeer &singlePeer) {
	auto request = QueuedExport{
		.session = session,
		.peer = singlePeer,
	};
	if (_activeFinished && _queue.empty()) {
		_queueCompleted = 0;
		reset();
	}
	if (_controller) {
		enqueue(std::move(request));
	} else {
		startQueued(std::move(request));
	}
}

void Manager::showPanel(not_null<Main::Session*> session) {
	if (_panel) {
		if (&_panel->session() == session) {
			_panel->activatePanel();
		}
	} else {
		start(session);
	}
}

void Manager::enqueue(QueuedExport &&request) {
	if (!request.session || !_panel || &_panel->session() != request.session
		|| _queue.size() >= kMaxQueuedExports) {
		return;
	}
	const auto key = InputPeerKey(request.peer);
	for (const auto &queued : _queue) {
		if (queued.session == request.session
			&& queued.topicRootId == request.topicRootId
			&& InputPeerKey(queued.peer) == key) {
			return;
		}
	}
	// Reuse the options of the export that is currently running and start
	// this one automatically when the queue reaches it.
	if (_panel) {
		request.settings = _panel->templateSettings();
	}
	request.autoStart = true;
	const auto session = request.session;
	_queue.push_back(std::move(request));
	saveQueue(session);
	_queueChanges.fire({});
	LOG(("Export Info: Queued export request, %1 pending."
		).arg(int(_queue.size())));
}

void Manager::saveQueue(not_null<Main::Session*> session) const {
	QByteArray bytes;
	QDataStream out(&bytes, QIODevice::WriteOnly);
	out.setVersion(QDataStream::Qt_5_15);
	const auto count = std::count_if(_queue.begin(), _queue.end(), [&](const auto &job) {
		return job.session == session;
	});
	out << quint32(1) << quint32(count);
	for (const auto &job : _queue) {
		if (job.session != session) {
			continue;
		}
		WritePeer(out, job.peer);
		const auto &s = job.settings;
		out << qint32(job.topicRootId.bare) << quint64(job.topicPeerId)
			<< job.topicTitle << s.path << quint32(s.format)
			<< quint32(s.types) << quint32(s.fullChats)
			<< quint32(s.media.types) << qint64(s.media.sizeLimit)
			<< s.includeDeleted << s.packageAsZip;
	}
	const auto snapshot = count ? bytes.toBase64().toStdString() : std::string();
	if (!TeleForge::Storage::saveExportQueue(session->userId().bare, snapshot)) {
		LOG(("Export Info: Could not persist pending jobs."));
	}
}

void Manager::restoreQueue(not_null<Main::Session*> session) {
	const auto accountId = session->userId().bare;
	const auto weak = base::make_weak(session.get());
	crl::async([=] {
		auto active = FindResumableExport(accountId);
		crl::on_main([weak, active = std::move(active)]() mutable {
			if (const auto session = weak.get()) {
				Core::App().exportManager().restorePending(session, std::move(active));
			}
		});
	});
}

void Manager::restorePending(
		not_null<Main::Session*> session,
		std::optional<Settings> active) {
	if (_controller || !_queue.empty()) {
		return;
	}
	_queueCompleted = 0;
	const auto startActive = [&] {
		if (!active) {
			return false;
		}
		startQueued(QueuedExport{
			.session = session,
			.peer = active->singlePeer,
			.settings = std::move(*active),
			.autoStart = true,
		});
		return true;
	};
	const auto snapshot = TeleForge::Storage::loadExportQueue(session->userId().bare);
	if (!snapshot || snapshot->empty() || snapshot->size() > 1024 * 1024) {
		startActive();
		return;
	}
	QDataStream in(QByteArray::fromBase64(QByteArray::fromStdString(*snapshot)));
	in.setVersion(QDataStream::Qt_5_15);
	quint32 version = 0, count = 0;
	in >> version >> count;
	if (version != 1 || !count || count > kMaxQueuedExports) {
		return;
	}
	auto restored = std::vector<QueuedExport>();
	for (auto i = quint32(0); i != count; ++i) {
		const auto peer = ReadPeer(in);
		if (!peer) {
			return;
		}
		auto job = QueuedExport{ .session = session, .peer = *peer };
		qint32 topic = 0;
		quint64 topicPeer = 0;
		quint32 format = 0, types = 0, full = 0, media = 0;
		qint64 size = 0;
		auto &s = job.settings;
		in >> topic >> topicPeer >> job.topicTitle >> s.path >> format
			>> types >> full >> media >> size >> s.includeDeleted >> s.packageAsZip;
		if (in.status() != QDataStream::Ok || format > quint32(Output::Format::HtmlAndJson)) {
			return;
		}
		job.topicRootId = MsgId(topic);
		job.topicPeerId = topicPeer;
		job.autoStart = true;
		s.format = Output::Format(format);
		s.types = Settings::Types::from_raw(types);
		s.fullChats = Settings::Types::from_raw(full);
		s.media.types = MediaSettings::Types::from_raw(media);
		s.media.sizeLimit = size;
		if (!s.media.validate()) {
			return;
		}
		restored.push_back(std::move(job));
	}
	if (!in.atEnd()) {
		return;
	}
	_queue = std::move(restored);
	if (startActive()) {
		return;
	}
	auto next = std::move(_queue.front());
	_queue.erase(_queue.begin());
	saveQueue(session);
	startQueued(std::move(next));
}

void Manager::startQueued(QueuedExport &&request) {
	Expects(_controller == nullptr);
	_activeFinished = false;

	if (!request.session) {
		return;
	}
	_controller = request.topicRootId
		? std::make_unique<Controller>(
			&request.session->mtp(),
			request.peer,
			int32(request.topicRootId.bare),
			request.topicPeerId,
			request.topicTitle)
		: std::make_unique<Controller>(
			&request.session->mtp(),
			request.peer);
	setupPanel(request.session, request.settings, request.autoStart);
	_queueChanges.fire({});
}

void Manager::setupPanel(
		not_null<Main::Session*> session,
		const Settings &settings,
		bool autoStart) {
	_panel = std::make_unique<View::PanelController>(
		session,
		_controller.get(),
		settings,
		autoStart);
	session->account().sessionChanges(
	) | rpl::filter([=](Main::Session *value) {
		return (value != session);
	}) | rpl::on_next([=] {
		_queueCompleted = 0;
		_queue.clear();
		reset();
	}, _panel->lifetime());

	_viewChanges.fire(_panel.get());

	_panel->stopRequests(
	) | rpl::on_next([=] {
		LOG(("Export Info: Stop requested."));
		stop();
	}, _controller->lifetime());

	_controller->state(
	) | rpl::filter([](const State &state) {
		return v::is<FinishedState>(state)
			|| v::is<CancelledState>(state)
			|| v::is<ApiErrorState>(state)
			|| v::is<OutputErrorState>(state);
	}) | rpl::on_next([=](const State &state) {
		if (v::is<FinishedState>(state) && !_activeFinished) {
			_activeFinished = true;
			++_queueCompleted;
		}
		_queueChanges.fire({});
		scheduleNext();
	}, _panel->lifetime());
}

void Manager::scheduleNext() {
	if (_startingNext || _queue.empty() || !_controller) {
		return;
	}
	_startingNext = true;
	const auto session = _queue.front().session;
	const auto generation = _queueGeneration;
	base::call_delayed(kStartNextDelay, session, [=] {
		if (generation != _queueGeneration) {
			return;
		}
		_startingNext = false;
		if (_queue.empty()) {
			return;
		}
		auto next = std::move(_queue.front());
		_queue.erase(_queue.begin());
		saveQueue(session);
		LOG(("Export Info: Starting queued export, %1 left."
			).arg(int(_queue.size())));
		reset();
		startQueued(std::move(next));
	});
}

rpl::producer<QueueViewState> Manager::queueView() const {
	return _queueChanges.events_starting_with({}) | rpl::map([=] {
		auto result = QueueViewState();
		result.completed = _queueCompleted;
		result.total = _queueCompleted + int(_queue.size())
			+ (_controller && !_activeFinished ? 1 : 0);
		for (const auto &job : _queue) {
			const auto id = job.peer.match([](const MTPDinputPeerUser &p) {
				return peerFromUser(UserId(p.vuser_id().v));
			}, [](const MTPDinputPeerChat &p) {
				return peerFromChat(ChatId(p.vchat_id().v));
			}, [](const MTPDinputPeerChannel &p) {
				return peerFromChannel(ChannelId(p.vchannel_id().v));
			}, [&](const MTPDinputPeerSelf &) {
				return peerFromUser(job.session->userId());
			}, [](const auto &) { return PeerId(); });
			const auto peer = id ? job.session->data().peerLoaded(id) : nullptr;
			result.pending.push_back(!job.topicTitle.isEmpty()
				? job.topicTitle
				: peer ? peer->name() : u"Chat %1"_q.arg(id.value));
		}
		return result;
	});
}

void Manager::moveQueued(int from, int to) {
	if (from < 0 || to < 0 || from == to
		|| from >= int(_queue.size()) || to >= int(_queue.size())) {
		return;
	}
	auto job = std::move(_queue[from]);
	_queue.erase(_queue.begin() + from);
	_queue.insert(_queue.begin() + to, std::move(job));
	saveQueue(_queue[to].session);
}

rpl::producer<View::PanelController*> Manager::currentView(
) const {
	return _viewChanges.events_starting_with(_panel.get());
}

bool Manager::inProgress() const {
	return _controller != nullptr;
}

bool Manager::inProgress(not_null<Main::Session*> session) const {
	return _panel && (&_panel->session() == session);
}

void Manager::stopWithConfirmation(
		Fn<void()> callback,
		bool keepPending) {
	if (!_panel) {
		callback();
		return;
	}
	auto closeAndCall = [=, callback = std::move(callback)]() mutable {
		auto saved = std::move(callback);
		LOG(("Export Info: Stop With Confirmation."));
		if (keepPending) {
			_queue.clear();
			reset();
		} else {
			stop();
		}
		if (saved) {
			saved();
		}
	};
	_panel->stopWithConfirmation(std::move(closeAndCall), keepPending);
}

void Manager::stop() {
	_queueCompleted = 0;
	_queue.clear();
	if (_panel) {
		saveQueue(&_panel->session());
	}
	reset();
}

void Manager::reset() {
	++_queueGeneration;
	_startingNext = false;
	if (_panel) {
		LOG(("Export Info: Destroying."));
		_panel = nullptr;
		_viewChanges.fire(nullptr);
	}
	_controller = nullptr;
}

} // namespace Export
