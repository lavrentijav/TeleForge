#pragma once

#include "main/main_session.h"
#include "tfc/features/archive/archive_module.h"

#include <optional>

#include <QByteArray>
#include <QString>

namespace TeleForge::Sync {

// PostgreSQL cloud backend for TeleForge sync. Uses a proper relational schema
// (teleforge_messages + teleforge_events + teleforge_embeddings): one row per
// captured message with an encrypted, text-sized payload; ids are blinded with
// HMAC so they can be indexed without leaking real values, and tenants are
// isolated both by the opaque tenant id and by per-account encryption.
//
// The local SQLite unified DB always remains the source of truth; Postgres is
// a best-effort replication target. Uploads/downloads that fail (offline /
// unreachable) leave the local state untouched and are retried by the scheduler.

// Opaque, stable tenant id for the account (SHA-256 hex of account identity).
[[nodiscard]] QString PgTenantId(not_null<Main::Session*> session);

// Archive module configuration for this account and the saved PostgreSQL
// destination; empty when the key is not 32 bytes or PostgreSQL is not compiled in.
[[nodiscard]] std::optional<Archive::Config> PgArchiveConfig(
	not_null<Main::Session*> session,
	const QByteArray &archiveKey);

// Connection string currently saved in the settings (empty when unset).
[[nodiscard]] QString PgConnStringFromSettings();

void RunPgUpload(
	not_null<Main::Session*> session,
	const QByteArray &syncKey,
	const QByteArray &archiveKey,
	Fn<void(bool ok, QString error)> done,
	Fn<void(int done, int total)> onProgress = nullptr);
void RunPgArchiveRecovery(
	not_null<Main::Session*> session,
	const QByteArray &archiveKey,
	Fn<void(bool ok, QString message)> done);

void RunPgArchiveUpload(
	not_null<Main::Session*> session,
	const QByteArray &archiveKey,
	Fn<void(bool more)> done);
void RunPgDownload(
	not_null<Main::Session*> session,
	const QByteArray &syncKey,
	qint64 afterSeq,
	Fn<void(bool ok, QString error)> done);

// Cheap freshness probe: reads the stored fingerprint and the server update
// counter, not the snapshot itself. `lastSeq` is the value peers compare;
// `sha256` is empty when the tenant has never uploaded.
void PgFetchRemoteStamp(
	not_null<Main::Session*> session,
	Fn<void(bool ok, QString sha256, qint64 revision, qint64 lastSeq, QString error)> done);

// Connectivity check for the settings UI. Runs off the main thread.
void PgTestConnection(
	const QString &connString,
	Fn<void(bool ok, QString error)> done);

} // namespace TeleForge::Sync
