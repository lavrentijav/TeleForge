// Copyright @Radolyn, 2026

#include "tfc/features/teleforge/tf_peer_archive_scheduler.h"

#include "apiwrap.h"
#include "tfc/tf_settings.h"
#include "tfc/features/spy/online_history_storage.h"
#include "tfc/features/teleforge/teleforge_unified_db.h"
#include "tfc/features/teleforge/tf_peer_archive.h"
#include "tfc/features/teleforge/tf_peer_archive_entities.h"
#include "tfc/features/teleforge/tf_peer_archive_scanner.h"
#include "base/call_delayed.h"
#include "base/flat_map.h"
#include "base/flat_set.h"
#include "base/unixtime.h"
#include "data/data_folder.h"
#include "data/data_peer_id.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "dialogs/dialogs_main_list.h"
#include "history/history.h"

#include <algorithm>

namespace TeleForge::PeerArchive {
namespace {

using sqlite_orm::c;
using sqlite_orm::where;

constexpr auto kSchedulerTickMs = 5000;

enum class PollKind {
	Chat,
};

struct DueItem {
	PollKind kind = PollKind::Chat;
	long long id = 0;
	int overdue = 0;
};

auto &LastChatPoll() {
	static auto result = base::flat_map<long long, int>();
	return result;
}

auto &OnlinePrecision() {
	static auto result = base::flat_map<long long, int>();
	return result;
}

auto &Scheduled() {
	static auto scheduled = false;
	return scheduled;
}

[[nodiscard]] bool ShouldRun() {
	return archiveEnabled() || TeleForge::Spy::spyModeGloballyEnabled();
}

void CollectChats(
		not_null<Main::Session*> session,
		not_null<const Dialogs::MainList*> list,
		int chatInterval,
		int now,
		std::vector<DueItem> &candidates) {
	if (!list->loaded()) {
		return;
	}
	for (const auto &row : list->indexed()->all()) {
		const auto history = row->history();
		if (!history) {
			continue;
		}
		const auto peer = history->peer;
		if (peer->isUser() || peer->isSelf()) {
			continue;
		}
		const auto id = static_cast<long long>(SerializePeerId(peer->id));
		const auto lastIt = LastChatPoll().find(id);
		const auto last = (lastIt != end(LastChatPoll())) ? lastIt->second : 0;
		candidates.push_back({
			.kind = PollKind::Chat,
			.id = id,
			.overdue = now - last - chatInterval,
		});
	}
}


void PollChat(not_null<Main::Session*> session, not_null<PeerData*> peer) {
	scanOpenedChat(session, peer);
	LastChatPoll()[static_cast<long long>(SerializePeerId(peer->id))]
		= base::unixtime::now();
}

void ProcessTick(not_null<Main::Session*> session) {
	if (!ShouldRun()) {
		return;
	}
	if (archiveApiWaitMs() > 0) {
		return;
	}
	const auto &settings = TfSettings::getInstance();
	const auto now = base::unixtime::now();
	const auto chatInterval = settings.archiveChatRefreshSeconds();

	auto candidates = std::vector<DueItem>();
	CollectChats(
		session,
		session->data().chatsList(),
		chatInterval,
		now,
		candidates);
	if (const auto folder = session->data().folderLoaded(Data::Folder::kId)) {
		CollectChats(
			session,
			session->data().chatsList(folder),
			chatInterval,
			now,
			candidates);
	}

	if (candidates.empty()) {
		return;
	}
	const auto best = ranges::max_element(
		candidates,
		std::less<>(),
		&DueItem::overdue);
	if (best == end(candidates) || best->overdue < 0) {
		return;
	}
	if (!archiveTakeApiSlot()) {
		return;
	}

	switch (best->kind) {
	case PollKind::Chat: {
		const auto peer = session->data().peerLoaded(
			DeserializePeerId(static_cast<quint64>(best->id)));
		if (peer) {
			PollChat(session, peer);
		}
		break;
	}
	}
}

void ScheduleTick(not_null<Main::Session*> session) {
	if (Scheduled()) {
		return;
	}
	Scheduled() = true;
	base::call_delayed(kSchedulerTickMs, session, [=] {
		Scheduled() = false;
		ProcessTick(session);
		ScheduleTick(session);
	});
}

} // namespace

void attachScheduler(not_null<Main::Session*> session) {
	ScheduleTick(session);
}

int onlinePollPrecisionSeconds(long long userId) {
	const auto i = OnlinePrecision().find(userId);
	return (i != end(OnlinePrecision())) ? i->second : 60;
}

void setOnlinePollPrecisionSeconds(long long userId, int seconds) {
	OnlinePrecision()[userId] = seconds;
}

int roundTimestampToPrecision(int timestamp, int precisionSeconds) {
	if (!timestamp || precisionSeconds <= 0) {
		return timestamp;
	}
	return (timestamp / precisionSeconds) * precisionSeconds;
}

QString formatTimestampWithPrecision(int timestamp, int precisionSeconds) {
	if (!timestamp) {
		return u"—"_q;
	}
	const auto rounded = roundTimestampToPrecision(timestamp, precisionSeconds);
	const auto dt = QDateTime::fromSecsSinceEpoch(rounded);
	if (precisionSeconds >= 3600) {
		return dt.toString(u"dd.MM.yyyy HH:00"_q);
	}
	if (precisionSeconds >= 60) {
		return dt.toString(u"dd.MM.yyyy HH:mm"_q);
	}
	return dt.toString(u"dd.MM.yyyy HH:mm:ss"_q);
}

} // namespace TeleForge::PeerArchive
