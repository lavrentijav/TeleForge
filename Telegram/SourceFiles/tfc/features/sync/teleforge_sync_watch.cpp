// Copyright @Radolyn, 2026
#include "tfc/features/sync/teleforge_sync_watch.h"

#include "tfc/features/sync/teleforge_sync.h"
#include "tfc/features/sync/teleforge_sync_pg.h"
#include "tfc/features/teleforge/teleforge_core.h"
#include "main/main_session.h"

#include <QtCore/QByteArray>
#include <QtCore/QString>

#include <crl/crl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

#include <libpq-fe.h>

#ifdef Q_OS_WIN
#include <winsock2.h>
#else
#include <sys/select.h>
#endif

namespace TeleForge::Sync {
namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kPingInterval = std::chrono::seconds(10);
constexpr auto kPingDeadline = std::chrono::seconds(5);
constexpr auto kChannel = "tf_sync";
constexpr auto kPostgresBackend = 1;
constexpr auto kReconnectMaxSeconds = 30;

std::thread gThread;
std::atomic<bool> gStop{ false };
std::atomic<bool> gRefreshQueued{ false };

// Waits up to `timeoutMs` for the socket to become readable.
// Returns 1 when ready, 0 on timeout, -1 on error.
int WaitSocket(int fd, int timeoutMs) {
	if (fd < 0) {
		return -1;
	}
	fd_set set;
	FD_ZERO(&set);
	FD_SET(fd, &set);
	timeval tv = { timeoutMs / 1000, (timeoutMs % 1000) * 1000 };
	const auto result = ::select(fd + 1, &set, nullptr, nullptr, &tv);
	return (result < 0) ? -1 : result;
}

void PostRefresh(Main::Session *session) {
	if (!session || gRefreshQueued.exchange(true)) {
		return;
	}
	crl::on_main(session, [=] {
		gRefreshQueued.store(false);
		if (TeleForge::LoadPersonalityCore()) {
			TeleForge::Sync::checkRemoteFreshness(
				not_null<Main::Session*>(session));
		}
	});
}

// `SELECT 1` with a client-side deadline: a half-dead TCP connection returns
// nothing for a long time, and only the client can decide that it is gone.
bool Ping(PGconn *conn) {
	if (!conn || PQsendQuery(conn, "SELECT 1") == 0) {
		return false;
	}
	const auto deadline = Clock::now() + kPingDeadline;
	while (Clock::now() < deadline) {
		const auto ready = WaitSocket(PQsocket(conn), 100);
		if (ready < 0) {
			return false;
		} else if (!ready) {
			continue;
		}
		if (PQconsumeInput(conn) == 0) {
			return false;
		}
		if (PQisBusy(conn)) {
			continue;
		}
		auto ok = false;
		while (auto res = PQgetResult(conn)) {
			if (PQresultStatus(res) == PGRES_TUPLES_OK) {
				ok = true;
			}
			PQclear(res);
		}
		return ok;
	}
	return false;
}

void HandleNotifications(PGconn *conn, const QString &tenant, Main::Session *session) {
	while (auto notification = PQnotifies(conn)) {
		const auto payload = QByteArray(
			notification->extra ? notification->extra : "");
		PQfreemem(notification);
		const auto colon = payload.indexOf(':');
		const auto owner = (colon > 0)
			? QString::fromUtf8(payload.left(colon))
			: QString::fromUtf8(payload);
		if (owner == tenant) {
			PostRefresh(session);
		}
	}
}

void Loop(QString connString, QString tenant, Main::Session *session) {
	auto backoff = 1;
	while (!gStop.load()) {
		auto conn = PQconnectdb(connString.toUtf8().constData());
		if (!conn || PQstatus(conn) != CONNECTION_OK) {
			if (conn) {
				PQfinish(conn);
			}
			for (auto i = 0; i != backoff && !gStop.load(); ++i) {
				std::this_thread::sleep_for(std::chrono::seconds(1));
			}
			backoff = std::min(backoff * 2, kReconnectMaxSeconds);
			continue;
		}
		backoff = 1;
		auto listened = false;
		const auto listenSql = QByteArray("LISTEN ") + kChannel;
		if (auto res = PQexec(conn, listenSql.constData())) {
			listened = (PQresultStatus(res) == PGRES_COMMAND_OK);
			PQclear(res);
		}
		if (!listened) {
			PQfinish(conn);
			continue;
		}
		// Catch up on everything missed while disconnected.
		PostRefresh(session);
		auto lastPing = Clock::now();
		auto alive = true;
		while (!gStop.load() && alive) {
			const auto ready = WaitSocket(PQsocket(conn), 1000);
			if (ready < 0) {
				alive = false;
				break;
			}
			if (ready > 0) {
				if (PQconsumeInput(conn) == 0) {
					alive = false;
					break;
				}
				while (auto res = PQgetResult(conn)) {
					PQclear(res);
				}
				HandleNotifications(conn, tenant, session);
			}
			const auto now = Clock::now();
			if (now - lastPing >= kPingInterval) {
				if (!Ping(conn)) {
					alive = false;
				}
				lastPing = now;
			}
		}
		PQfinish(conn);
		if (gStop.load()) {
			break;
		}
	}
}

} // namespace

void StartWatcher(not_null<Main::Session*> session) {
	StopWatcher();
	const auto core = LoadPersonalityCore();
	if (!core
		|| !core->memorySyncEnabled
		|| core->cloudBackend != kPostgresBackend) {
		return;
	}
	const auto connString = PgConnStringFromSettings();
	if (connString.isEmpty()) {
		return;
	}
	const auto tenant = PgTenantId(session);
	gStop.store(false);
	gRefreshQueued.store(false);
	gThread = std::thread([=] {
		Loop(connString, tenant, session.get());
	});
}

void StopWatcher() {
	gStop.store(true);
	if (gThread.joinable()) {
		gThread.join();
	}
}

void RestartWatcher(not_null<Main::Session*> session) {
	StartWatcher(session);
}

} // namespace TeleForge::Sync
