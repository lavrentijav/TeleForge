// Copyright @Radolyn, 2026
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QString>

#include <vector>

namespace TeleForge::Sync {

// One replicated message (a locally captured deleted or edited message). Ids
// are blinded with HMAC so the remote DB can index/match without learning them;
// `payload` is the AES-GCM encrypted, JSON-serialized full message record.
struct SyncMessageRow {
	QString contentHash;   // stable cross-device merge key (already a hash)
	QString chatIdH;       // HMAC(peerId)
	QString accountIdH;    // HMAC(fromId — the sender)
	QString messageIdH;    // HMAC(messageId)
	bool deleted = false;  // came from the DeletedMessage table
	bool edited = false;   // came from the EditedMessage table
	long long date = 0;
	long long editDate = 0;
	QByteArray payload;
};

// Reads the local DeletedMessage + EditedMessage tables and builds encrypted,
// id-blinded rows. MUST run on the main thread (touches the SQLite unified DB).
[[nodiscard]] std::vector<SyncMessageRow> CollectMessageRows(
	const QByteArray &key);

// Same as CollectMessageRows, but only rows not yet confirmed as uploaded to
// `backend` (a stable name such as "pg" or "mysql"). Delta upload: a row is
// marked after the remote write succeeds, so a failed run is retried.
[[nodiscard]] std::vector<SyncMessageRow> CollectPendingMessageRows(
	const QByteArray &key,
	const QString &backend);

// Confirmed uploads belong to one destination, account and encryption key.
[[nodiscard]] QString UploadScope(
	const QByteArray &key,
	const QString &connection,
	const QByteArray &tenant);

// Forgets every confirmed upload, so the next upload resends all rows. Needed
// after the archive key changes: remote rows still hold the old ciphertext.
void ForgetUploadedRows();

// Records rows as confirmed-uploaded for `backend`. Call only after success.
void MarkMessageRowsUploaded(
	const std::vector<SyncMessageRow> &rows,
	const QString &backend);

// Decrypts rows and merges them into the local unified DB (idempotent, keyed on
// contentHash and event type). Returns false if any row could not be applied.
// MUST run on the main thread. Successfully applied rows can be retried safely.
bool ApplyMessageRows(
	const std::vector<SyncMessageRow> &rows,
	const QByteArray &key);

} // namespace TeleForge::Sync
