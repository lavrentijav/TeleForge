#pragma once

#include "main/main_session.h"

namespace TeleForge::Sync {

void initialize();
void scheduleArchiveCatchUp(not_null<Main::Session*> session);
void scheduleUploadDebounced(not_null<Main::Session*> session);
void syncNow(not_null<Main::Session*> session, Fn<void(QString message)> done);
// Pushes the entire local store to the configured cloud backend right now
// (upload only, no download/merge). Intended for an explicit "export local DB"
// action in the settings UI. `onProgress(done, total)` fires on the main thread
// as rows are uploaded (DB backends only).
void uploadNow(
	not_null<Main::Session*> session,
	Fn<void(QString message)> done,
	Fn<void(int done, int total)> onProgress = nullptr);
void tryDownloadOnStartup(not_null<Main::Session*> session);
// Compares the fingerprint the cloud backend stored for the last uploaded
// snapshot with the local fact set. `done` receives whether the local copy is
// behind; when it is, a download is started automatically.
void checkRemoteFreshness(
	not_null<Main::Session*> session,
	Fn<void(bool stale, QString error)> done = nullptr);
// Creates the dedicated sync chat right away (no-op if sync is disabled or the
// chat already exists). Safe to call repeatedly.
void ensureSyncChat(
	not_null<Main::Session*> session,
	Fn<void(bool ok, QString message)> done = nullptr);
// Explicit read-only PostgreSQL recovery into a new, separate local staging DB.
void recoverArchiveToStaging(
	not_null<Main::Session*> session,
	Fn<void(bool ok, QString message)> done);
void setExportKey(const QByteArray &key);
// Sets the archive passphrase for this session. Loads the account salt from the
// own-account note, or creates and publishes one on the first device. Until
// `done(true)`, sync keeps using the legacy per-device key.
void setArchivePassphrase(
	not_null<Main::Session*> session,
	const QByteArray &passphrase,
	Fn<void(bool ok, QString error)> done = nullptr);

} // namespace TeleForge::Sync
