#include "tfc/features/spy/exact_presence.h"

#include "tfc/features/spy/exact_presence_store.h"
#include "tfc/features/archive/archive_hooks.h"
#include "logs.h"
#include "settings.h"

#include <QtCore/QDir>
#include <QtCore/QPointer>

#include <crl/crl_on_main.h>

#include <chrono>
#include <utility>

namespace TeleForge::Spy {
namespace {

ExactPresenceStore &Store() {
	const auto workingDir = QString(cWorkingDir());
	static auto store = ExactPresenceStore(
		QDir::cleanPath((workingDir.isEmpty() ? QStringLiteral(".") : workingDir)
			+ QStringLiteral("/tdata/teleforge_exact_presence.sqlite")).toUtf8().toStdString(),
		[](const std::string &error) {
			LOG(("Exact presence storage failed: %1").arg(QString::fromStdString(error)));
		});
	return store;
}

} // namespace

void RecordExactPresence(uint64 accountId, uint64 userId, const MTPUserStatus &status) {
	const auto online = status.type() == mtpc_userStatusOnline;
	const auto offline = status.type() == mtpc_userStatusOffline;
	if (!online && !offline) {
		return;
	}
	const auto lastOnline = offline
		? status.c_userStatusOffline().vwas_online().v
		: 0;
	if (offline && lastOnline <= 0) {
		return;
	}
	const auto observedAt = std::chrono::duration_cast<std::chrono::seconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();
	Store().append({
		std::int64_t(accountId),
		std::int64_t(userId),
		observedAt,
		lastOnline,
		online,
	});
	// The same observation goes to the cloud archive (queued locally first).
	TeleForge::Archive::capturePresence(accountId, userId, online, lastOnline, observedAt);
}

void ReadLatestExactPresence(
		uint64 accountId,
		uint64 userId,
		QObject *context,
		std::function<void(ExactPresenceReadResult)> callback) {
	if (!context || !callback) return;
	const auto weak = QPointer<QObject>(context);
	Store().readLatest(
		std::int64_t(accountId),
		std::int64_t(userId),
		[weak, callback = std::move(callback)](ExactPresenceReadResult result) mutable {
			crl::on_main([weak, callback = std::move(callback), result = std::move(result)]() mutable {
				if (weak) callback(std::move(result));
			});
		});
}

} // namespace TeleForge::Spy
