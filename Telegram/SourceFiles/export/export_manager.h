/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_msg_id.h"
#include "export/export_settings.h"

#include <vector>

class PeerData;

namespace Ui {
class BoxContent;
} // namespace Ui

namespace Main {
class Session;
} // namespace Main

namespace Export {

class Controller;

struct QueueViewState {
	QStringList pending;
	int completed = 0;
	int total = 0;
};

namespace View {
class PanelController;
} // namespace View

class Manager final {
public:
	Manager();
	~Manager();

	void start(not_null<PeerData*> peer);
	void showPanel(not_null<Main::Session*> session);
	void start(
		not_null<Main::Session*> session,
		const MTPInputPeer &singlePeer = MTP_inputPeerEmpty());
	void startTopic(
		not_null<PeerData*> peer,
		MsgId topicRootId,
		const QString &topicTitle);

	[[nodiscard]] rpl::producer<QueueViewState> queueView() const;
	void moveQueued(int from, int to);

	[[nodiscard]] int queuedCount() const {
		return int(_queue.size());
	}

	[[nodiscard]] rpl::producer<View::PanelController*> currentView() const;
	[[nodiscard]] bool inProgress() const;
	[[nodiscard]] bool inProgress(not_null<Main::Session*> session) const;
	void stopWithConfirmation(Fn<void()> callback, bool keepPending = false);
	void stop();
	void restoreQueue(not_null<Main::Session*> session);

private:
	struct QueuedExport {
		Main::Session *session = nullptr;
		MTPInputPeer peer;
		MsgId topicRootId = 0;
		uint64 topicPeerId = 0;
		QString topicTitle;
		Settings settings;
		bool autoStart = false;
	};

	void enqueue(QueuedExport &&request);
	void startQueued(QueuedExport &&request);
	void scheduleNext();
	void restorePending(not_null<Main::Session*> session, std::optional<Settings> active);
	void saveQueue(not_null<Main::Session*> session) const;
	void reset();
	void setupPanel(
		not_null<Main::Session*> session,
		const Settings &settings,
		bool autoStart);

	std::unique_ptr<Controller> _controller;
	std::unique_ptr<View::PanelController> _panel;
	rpl::event_stream<View::PanelController*> _viewChanges;
	std::vector<QueuedExport> _queue;
	rpl::event_stream<> _queueChanges;
	int _queueCompleted = 0;
	bool _activeFinished = false;
	bool _startingNext = false;
	uint64 _queueGeneration = 0;

};

} // namespace Export
