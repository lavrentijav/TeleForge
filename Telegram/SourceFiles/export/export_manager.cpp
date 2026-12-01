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
#include "main/main_session.h"
#include "main/main_account.h"
#include "ui/layers/box_content.h"
#include "base/call_delayed.h"
#include "base/unixtime.h"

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
	if (_controller) {
		enqueue(std::move(request));
	} else {
		startQueued(std::move(request));
	}
}

void Manager::enqueue(QueuedExport &&request) {
	if (!request.session || _queue.size() >= kMaxQueuedExports) {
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
	_queue.push_back(std::move(request));
	LOG(("Export Info: Queued export request, %1 pending."
		).arg(int(_queue.size())));
}

void Manager::startQueued(QueuedExport &&request) {
	Expects(_controller == nullptr);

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
		stop();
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
	}) | rpl::on_next([=] {
		scheduleNext();
	}, _panel->lifetime());
}

void Manager::scheduleNext() {
	if (_startingNext || _queue.empty() || !_controller) {
		return;
	}
	_startingNext = true;
	const auto session = _queue.front().session;
	base::call_delayed(kStartNextDelay, session, [=] {
		_startingNext = false;
		if (_queue.empty()) {
			return;
		}
		auto next = std::move(_queue.front());
		_queue.erase(_queue.begin());
		LOG(("Export Info: Starting queued export, %1 left."
			).arg(int(_queue.size())));
		reset();
		startQueued(std::move(next));
	});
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

void Manager::stopWithConfirmation(Fn<void()> callback) {
	if (!_panel) {
		callback();
		return;
	}
	auto closeAndCall = [=, callback = std::move(callback)]() mutable {
		auto saved = std::move(callback);
		LOG(("Export Info: Stop With Confirmation."));
		stop();
		if (saved) {
			saved();
		}
	};
	_panel->stopWithConfirmation(std::move(closeAndCall));
}

void Manager::stop() {
	_queue.clear();
	reset();
}

void Manager::reset() {
	if (_panel) {
		LOG(("Export Info: Destroying."));
		_panel = nullptr;
		_viewChanges.fire(nullptr);
	}
	_controller = nullptr;
}

} // namespace Export
