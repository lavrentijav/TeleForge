#include "tfc/features/archive/archive_hooks.h"

#include "tfc/data/messages_storage.h"
#include "tfc/features/sync/teleforge_sync.h"
#include "core/application.h"
#include "data/data_changes.h"
#include "data/data_session.h"
#include "main/main_session.h"

#include "base/flat_map.h"
#include "base/flat_set.h"
#include "base/unixtime.h"
#include "data/data_peer.h"
#include "data/data_user.h"
#include "logs.h"

#include <crl/crl_async.h>

#include <rpl/rpl.h>

namespace TeleForge::Archive {
namespace {

ConfigProvider &Provider() {
	static auto provider = ConfigProvider();
	return provider;
}

// The module does file I/O and the events can come in bursts, so the sealing
// and queueing run off the main thread. Order does not matter: every event
// carries its own observation time.
void Enqueue(std::uint64_t accountId, Cloud::ProfileArchiveEvent event) {
	const auto &provider = Provider();
	if (!provider || !accountId || !event.userId || event.observedAt <= 0) {
		return;
	}
	auto config = provider();
	if (!config || config->accountId != accountId) {
		return;
	}
	crl::async([config = std::move(*config), event = std::move(event)]() mutable {
		auto module = Module(std::move(config), nullptr);
		if (!module.enqueue(event)) {
			LOG(("TeleForge Archive: could not queue an observation."));
		}
	});
}

} // namespace

void setConfigProvider(ConfigProvider provider) {
	Provider() = std::move(provider);
}

void capturePresence(
		std::uint64_t accountId,
		std::uint64_t userId,
		bool online,
		std::int64_t lastOnline,
		std::int64_t observedAt) {
	auto event = Cloud::ProfileArchiveEvent();
	event.accountId = accountId;
	event.userId = userId;
	event.observedAt = std::uint64_t(observedAt);
	if (online) {
		event.value = Cloud::ExactPresence(Cloud::ExactOnline{});
	} else if (lastOnline > 0) {
		event.value = Cloud::ExactPresence(Cloud::ExactOffline{ std::uint64_t(lastOnline) });
	} else {
		return;
	}
	Enqueue(accountId, std::move(event));
}

void captureFact(
		std::uint64_t accountId,
		std::uint64_t userId,
		Cloud::ArchiveFact fact,
		std::int64_t observedAt) {
	// Last value per (user, kind, chat, message): a refresh that changes nothing
	// must not write a new row. Lives for the process, bounded by what we observe.
	static auto last = base::flat_map<std::string, std::string>();
	const auto key = std::to_string(userId) + ':' + std::to_string(int(fact.kind))
		+ ':' + std::to_string(fact.peerId) + ':'
		+ (fact.kind == Cloud::FactKind::PhotoChanged || fact.kind == Cloud::FactKind::EmojiStatus
			|| fact.kind == Cloud::FactKind::Reaction || fact.kind == Cloud::FactKind::Pinned
			|| fact.kind == Cloud::FactKind::Joined || fact.kind == Cloud::FactKind::Left
			? std::string() : std::to_string(fact.refId));
	const auto signature = std::to_string(fact.refId) + '|' + fact.value;
	const auto i = last.find(key);
	if (i != last.end() && i->second == signature) {
		return;
	}
	if (last.size() > 50000) {
		last.clear();
	}
	last[key] = signature;
	auto event = Cloud::ProfileArchiveEvent();
	event.accountId = accountId;
	event.userId = userId;
	event.observedAt = std::uint64_t(observedAt);
	event.value = std::move(fact);
	Enqueue(accountId, std::move(event));
}

void captureProfile(
		std::uint64_t accountId,
		std::uint64_t userId,
		std::string firstName,
		std::string lastName,
		std::string username,
		std::int64_t observedAt) {
	auto event = Cloud::ProfileArchiveEvent();
	event.accountId = accountId;
	event.userId = userId;
	event.observedAt = std::uint64_t(observedAt);
	event.value = Cloud::ProfileSnapshot{
		std::move(firstName), std::move(lastName), std::move(username) };
	Enqueue(accountId, std::move(event));
}

void captureEdit(not_null<HistoryItem*> item) {
	TfMessages::addEditedMessage(item);
}

void captureBeforeDelete(not_null<HistoryItem*> item) {
	TfMessages::snapshotEditsBeforeDelete(item);
}

void captureDeleted(not_null<HistoryItem*> item) {
	TfMessages::addDeletedMessage(item);
}

void attach(not_null<Main::Session*> session) {
	static auto attached = base::flat_set<not_null<Main::Session*>>();
	if (!attached.emplace(session).second) {
		return;
	}
	// Every change that another device should see: a new message, an edit or a
	// deletion. The sync layer batches bursts (10 s for databases, 10 minutes
	// for the Telegram chat).
	session->changes().messageUpdates(
		Data::MessageUpdate::Flag::NewAdded
		| Data::MessageUpdate::Flag::Edited
		| Data::MessageUpdate::Flag::Destroyed
	) | rpl::on_next([](const Data::MessageUpdate &) {
		if (const auto session = Core::App().maybePrimarySession()) {
			TeleForge::Sync::scheduleUploadDebounced(session);
		}
	}, session->lifetime());

	// Names and usernames: Telegram pushes the new values by itself, we only
	// remember what it told us.
	session->changes().peerUpdates(
		Data::PeerUpdate::Flag::Name | Data::PeerUpdate::Flag::Username
	) | rpl::on_next([=](const Data::PeerUpdate &update) {
		const auto user = update.peer->asUser();
		if (!user || user->isBot()) {
			return;
		}
		captureProfile(
			session->userId().bare,
			user->id.value & PeerId::kChatTypeMask,
			user->firstName.toStdString(),
			user->lastName.toStdString(),
			user->username().toStdString(),
			base::unixtime::now());
	}, session->lifetime());

	// What a profile shows beyond the name: photo, bio, phone, emoji status and
	// birthday. Telegram sends these on its own whenever it refreshes a user.
	session->changes().peerUpdates(
		Data::PeerUpdate::Flag::Photo
		| Data::PeerUpdate::Flag::About
		| Data::PeerUpdate::Flag::PhoneNumber
		| Data::PeerUpdate::Flag::EmojiStatus
		| Data::PeerUpdate::Flag::Birthday
		| Data::PeerUpdate::Flag::FullInfo
	) | rpl::on_next([=](const Data::PeerUpdate &update) {
		const auto user = update.peer->asUser();
		if (!user || user->isBot()) {
			return;
		}
		const auto account = session->userId().bare;
		const auto id = std::uint64_t(user->id.value & PeerId::kChatTypeMask);
		const auto now = std::int64_t(base::unixtime::now());
		using Kind = Cloud::FactKind;
		const auto photo = user->userpicPhotoId();
		if (photo != PeerData::kUnknownPhotoId) {
			captureFact(account, id, { Kind::PhotoChanged, 0, std::uint64_t(photo), {} }, now);
		}
		if (!user->about().isEmpty()) {
			captureFact(account, id, { Kind::About, 0, 0, user->about().toStdString() }, now);
		}
		if (!user->phone().isEmpty()) {
			captureFact(account, id, { Kind::Phone, 0, 0, user->phone().toStdString() }, now);
		}
		if (const auto status = user->emojiStatusId()) {
			captureFact(account, id, { Kind::EmojiStatus, 0, std::uint64_t(status.documentId), {} }, now);
		}
		if (const auto birthday = user->birthday()) {
			const auto text = birthday.year()
				? QString("%1.%2.%3").arg(birthday.day()).arg(birthday.month()).arg(birthday.year())
				: QString("%1.%2").arg(birthday.day()).arg(birthday.month());
			captureFact(account, id, { Kind::Birthday, 0, 0, text.toStdString() }, now);
		}
	}, session->lifetime());
}

} // namespace TeleForge::Archive
