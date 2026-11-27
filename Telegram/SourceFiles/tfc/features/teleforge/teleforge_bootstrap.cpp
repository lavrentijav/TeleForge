#include "tfc/features/teleforge/teleforge_bootstrap.h"

#include "tfc/features/archive/archive_hooks.h"
#include "tfc/features/archive/archive_search_service.h"
#include "tfc/features/plugins/plugin_manager.h"
#include "tfc/features/ghost/tf_ghost_read.h"
#include "tfc/features/plugins/plugin_runner.h"
#include "tfc/features/spy/online_history_storage.h"
#include "tfc/features/spy/online_tracker.h"
#include "tfc/features/subscription/teleforge_subscription.h"
#include "tfc/features/sync/teleforge_ssh_tunnel.h"
#include "tfc/features/sync/teleforge_sync.h"
#include "tfc/features/sync/teleforge_sync_watch.h"
#include "tfc/features/teleforge/teleforge_core.h"
#include "tfc/features/teleforge/teleforge_inference.h"
#include "tfc/features/teleforge/teleforge_llama_runtime.h"
#include "tfc/features/teleforge/teleforge_model_downloader.h"
#include "tfc/features/teleforge/teleforge_paths.h"
#include "tfc/features/teleforge/teleforge_storage.h"
#include "tfc/features/teleforge/tf_deleted_restore.h"
#include "tfc/features/teleforge/tf_peer_archive.h"
#include "core/application.h"
#include "data/data_changes.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_domain.h"
#include "main/main_session.h"

#include "base/flat_set.h"
#include "logs.h"

#include <rpl/rpl.h>

#include <QtCore/QCoreApplication>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QTimer>

namespace TeleForge {

void initialize() {
	LOG(("TeleForge::initialize — chain: Application::run -> TfInfra::init -> "
		"initDatabase (Ayu) then initTeleForge; opening teleforge.db under cWorkingDir"));
	Storage::initialize();

	if (!LoadPersonalityCore().has_value()) {
		LOG(("TeleForge: no PersonalityCore row yet, inserting DefaultPersonalityCore()"));
		PersistPersonalityCore(DefaultPersonalityCore());
	} else {
		LOG(("TeleForge: PersonalityCore row present, skipping default insert"));
	}
	TeleForgeLlamaBackendInit();
	TeleForgeEnsureModelsDirectoryExists();
	ApplyEndpointsFromStorage();
	TeleForge::Spy::initializeStorage();
	TeleForge::Sync::initialize();
	// Bring the search index up to date with everything stored so far.
	TeleForge::Archive::SearchService::startCatchUp();
	TeleForge::Plugins::initialize();
	const auto attachPeerArchive = [](not_null<Main::Session*> session) {
		static auto attached = base::flat_set<not_null<Main::Session*>>();
		if (attached.emplace(session).second) {
			TeleForge::PeerArchive::attachSession(session);
			TeleForge::Subscription::attachSession(session);
			TeleForge::DeletedRestore::attachSession(session);
			session->data().newItemAdded(
			) | rpl::on_next([](not_null<HistoryItem*> item) {
				if (!item->isRegular()) {
					return;
				}
				const auto payload = QJsonObject{
					{ u"peer_id"_q,
						QString::number(item->history()->peer->id.value) },
					{ u"message_id"_q, QString::number(item->id.bare) },
					{ u"out"_q, item->out() },
					{ u"text"_q, item->originalText().text },
				};
				const auto json = QString::fromUtf8(
					QJsonDocument(payload).toJson(QJsonDocument::Compact));
				Plugins::PluginRunner::fireEvent(
					item->out() ? u"message_out"_q : u"message_in"_q,
					json);
			}, session->lifetime());

			TeleForge::Archive::attach(session);
		}
	};
	if (const auto session = Core::App().maybePrimarySession()) {
		attachPeerArchive(session);
		TeleForge::GhostRead::flushIfNotGhost(session);
		// Create the dedicated sync chat right away (no-op when sync is off or
		// the chat already exists), then pull the latest bundle from it.
		// checkRemoteFreshness() owns the download decision: it pulls when the
		// server fingerprint differs, and falls back to an unconditional pull
		// for the backends that cannot report one.
		TeleForge::Sync::ensureSyncChat(session, [=](bool ok, QString) {
			TeleForge::Sync::checkRemoteFreshness(session);
		});
		// Instant reaction to remote writes (LISTEN/NOTIFY + keepalive ping).
		TeleForge::Sync::StartWatcher(session);
	}
	// Safety net for the notification channel: a NOTIFY can be missed while the
	// connection stays formally alive, so a rare poll still catches up.
	if (const auto app = QCoreApplication::instance()) {
		static auto poll = (QTimer*)nullptr;
		if (!poll) {
			poll = new QTimer(app);
			poll->setInterval(15 * 60 * 1000);
			QObject::connect(poll, &QTimer::timeout, [] {
				if (const auto session = Core::App().maybePrimarySession()) {
					TeleForge::Sync::checkRemoteFreshness(session);
				}
			});
			poll->start();
		}
	}
	static auto sessionChangesLifetime = rpl::lifetime();
	Core::App().domain().activeSessionChanges(
	) | rpl::on_next([=](Main::Session *session) {
		if (session) {
			attachPeerArchive(session);
			TeleForge::GhostRead::flushIfNotGhost(session);
			EnsureLocalEmbeddingModelReady();
		}
	}, sessionChangesLifetime);
	if (Core::App().maybePrimarySession()) {
		EnsureLocalEmbeddingModelReady();
	}
	LOG(("TeleForge::initialize finished — inference endpoints applied from storage"));

	if (const auto app = QCoreApplication::instance()) {
		QObject::connect(app, &QCoreApplication::aboutToQuit, [] {
			Spy::flushPending();
			Plugins::PluginRunner::shutdown();
			TeleForge::Sync::StopWatcher();
			ShutdownNativeChatLlama();
			ShutdownNativeEmbedLlama();
			Ssh::ShutdownAllTunnels();
		});
	}
}

} // namespace TeleForge
