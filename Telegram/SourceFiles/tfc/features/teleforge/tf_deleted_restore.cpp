// Copyright @Radolyn, 2026

#include "tfc/features/teleforge/tf_deleted_restore.h"

#include "api/api_text_entities.h"
#include "tfc/tf_settings.h"
#include "tfc/data/entities.h"
#include "tfc/data/messages_storage.h"
#include "tfc/data/tf_database.h"
#include "tfc/utils/tf_mapper.h"
#include "base/call_delayed.h"
#include "base/flat_set.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "dialogs/dialogs_key.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "ui/text/text_utilities.h"
#include "window/window_session_controller.h"

#include "logs.h"

#include <functional>
#include <map>

namespace TeleForge::DeletedRestore {
namespace {

constexpr auto kRestoreDelayMs = crl::time(400);
constexpr auto kRestoreAttempts = 10;
constexpr auto kAttachRetryMs = crl::time(500);
constexpr auto kAttachAttempts = 30;

// Restored rows are keyed by the storage row id, not by the original MsgId:
// the recreated item gets a local non-history id so it can never collide with
// the server id space, which means the stored row is the only stable identity
// we can use to keep a second pass from duplicating what is already on screen.
[[nodiscard]] auto &RestoredRows() {
	static auto value = std::map<PeerId, base::flat_set<TfId>>();
	return value;
}

[[nodiscard]] PeerData *ResolveAuthor(
		not_null<History*> history,
		TfId fromId) {
	if (!fromId) {
		return nullptr;
	}
	auto &owner = history->owner();
	if (const auto user = owner.userLoaded(UserId(fromId))) {
		return user;
	}
	if (const auto channel = owner.channelLoaded(ChannelId(fromId))) {
		return channel;
	}
	if (const auto chat = owner.chatLoaded(ChatId(fromId))) {
		return chat;
	}
	return nullptr;
}

void RestoreOne(
		not_null<History*> history,
		const TfMessageBase &stored) {
	auto text = Ui::Text::WithEntities(QString::fromStdString(stored.text));
	if (text.text.isEmpty()) {
		LOG(("TeleForge: skipped deleted message without text, id %1"
			).arg(stored.messageId));
		return;
	}
	const auto entities = TfMapper::deserializeTextWithEntities(
		stored.textEntities);
	text.entities = Api::EntitiesFromMTP(&history->session(), entities.v);

	const auto author = ResolveAuthor(history, stored.fromId);
	auto flags = MessageFlags(MessageFlag::Local | MessageFlag::HistoryEntry);
	if (author) {
		flags |= MessageFlag::HasFromId;
	}
	if (!stored.postAuthor.empty()) {
		flags |= MessageFlag::HasPostAuthor;
	}
	// A channel post is rendered without the author userpic column; restored
	// copies must keep that, otherwise they reserve empty space on the left.
	if (TfMessageIsPost(stored.flags)) {
		flags |= MessageFlag::Post;
	}

	// addNewLocalMessage() appends to the bottom of the chat; a restored
	// deletion has to land at the point it was originally sent, so the item is
	// created directly and placed by date instead. The id has to come from the
	// client message range: such items are registered as client-side messages
	// and re-inserted by History::checkLocalMessages() every time the chat
	// history is reloaded, so the restored copy survives a restart.
	const auto item = history->makeMessage({
		.id = history->session().data().nextLocalMessageId(),
		.flags = flags,
		.from = author ? author->id : PeerId(0),
		.date = stored.date ? stored.date : stored.entityCreateDate,
		.postAuthor = QString::fromStdString(stored.postAuthor),
	}, text, MTP_messageMediaEmpty());
	history->insertRestoredMessage(item);
	item->setDeleted();
}

} // namespace

// A chat switch must not re-read the stored rows when nothing new was saved:
// the SELECT below pulls up to deletedRestoreLimit() rows with all their columns.
// The map only contains peers that were scanned in this process: the revision
// counter starts at zero after a restart, so a missing entry must not be read
// as "already scanned with revision 0".
[[nodiscard]] auto &ScannedRevision() {
	static auto value = std::map<PeerId, unsigned long long>();
	return value;
}

void restoreForHistory(not_null<History*> history) {
	const auto &settings = TfSettings::getInstance();
	if (!settings.saveDeletedMessages() || !settings.showDeletedInChat()) {
		return;
	}
	const auto peer = history->peer;
	const auto limit = settings.deletedRestoreLimit();
	if (limit <= 0) {
		return;
	}
	const auto revision = TfDatabase::deletedMessagesRevision();
	const auto scanned = ScannedRevision().find(peer->id);
	if (scanned != end(ScannedRevision()) && scanned->second == revision) {
		return;
	}
	ScannedRevision()[peer->id] = revision;
	auto stored = TfMessages::getDeletedMessages(peer, 0, 0, 0, limit);
	LOG((u"TeleForge: deleted restore scan for chat %1, rows %2."_q
		).arg(peer->id.value
		).arg(int(stored.size())));
	if (stored.empty()) {
		return;
	}
	auto &restored = RestoredRows()[peer->id];
	auto added = 0;
	for (const auto &message : stored) {
		if (!restored.emplace(message.fakeId).second) {
			continue;
		}
		if (message.messageId
			&& history->owner().message(peer->id, MsgId(message.messageId))) {
			continue;
		}
		RestoreOne(history, message);
		++added;
	}
	if (added) {
		LOG(("TeleForge: restored %1 deleted message(s) into chat %2")
			.arg(added)
			.arg(peer->id.value));
	} else {
		LOG(("TeleForge: no deleted messages restored in chat %1, rows %2")
			.arg(peer->id.value)
			.arg(int(stored.size())));
	}
}

void attachSession(not_null<Main::Session*> session) {
	const auto attach = [=](not_null<Window::SessionController*> controller) {
		controller->activeChatValue(
		) | rpl::on_next([=](Dialogs::Key key) {
			const auto peer = key.peer();
			if (!peer) {
				return;
			}
			// The chat may be activated before its history is loaded.
			auto attempts = std::make_shared<int>(0);
			auto restore = std::make_shared<std::function<void()>>();
			std::weak_ptr<std::function<void()>> weakRestore = restore;
			*restore = [=] {
				if (const auto history = session->data().historyLoaded(peer)) {
					restoreForHistory(history);
					return;
				} else if (++*attempts < kRestoreAttempts) {
					if (const auto strong = weakRestore.lock()) {
						base::call_delayed(kRestoreDelayMs, session, *strong);
					}
				}
			};
			base::call_delayed(kRestoreDelayMs, session, *restore);
		}, controller->lifetime());
	};
	if (const auto controller = session->tryResolveWindow()) {
		attach(controller);
	} else {
		// The window may be created after the session is initialized.
		auto attempts = std::make_shared<int>(0);
		auto retry = std::make_shared<std::function<void()>>();
		std::weak_ptr<std::function<void()>> weakRetry = retry;
		*retry = [=] {
			if (const auto controller = session->tryResolveWindow()) {
				attach(controller);
			} else if (++*attempts < kAttachAttempts) {
				if (const auto strong = weakRetry.lock()) {
					base::call_delayed(kAttachRetryMs, session, *strong);
				}
			}
		};
		base::call_delayed(kAttachRetryMs, session, *retry);
	}
}

} // namespace TeleForge::DeletedRestore
