// Copyright @Radolyn, 2026
#pragma once

#include "base/basic_types.h"

#include <QtCore/QByteArray>
#include <QtCore/QString>

#include <optional>

#include "tfc/features/sync/teleforge_bootstrap_note.h"

namespace Main {
class Session;
} // namespace Main

namespace TeleForge::Sync {

// Random per-account salt for the passphrase key. It is not secret: every
// device must read the same value, and the passphrase stays the only secret.
[[nodiscard]] QByteArray GenerateAccountSalt();

// Text stored in the Telegram profile note of the user's own account.
[[nodiscard]] QString SaltNoteText(const QByteArray &salt);

// Returns the salt if `note` is a salt note written by SaltNoteText.
[[nodiscard]] std::optional<QByteArray> ParseSaltNote(const QString &note);

enum class BootstrapNoteStatus { Missing, Legacy, Linked, Unrecognized, RequestFailed };

struct BootstrapNoteResult {
	BootstrapNoteStatus status;
	std::optional<BootstrapNote::Reference> reference;
};

// Reads the current account's note from the server, not the peer cache.
void LoadCloudBootstrapNote(
	not_null<Main::Session*> session,
	Fn<void(BootstrapNoteResult)> done);

// Writes the salt into the own-account note (contacts.updateContactNote).
void SaveAccountSaltNote(
	not_null<Main::Session*> session,
	const QByteArray &salt,
	Fn<void(bool ok, QString error)> done);

} // namespace TeleForge::Sync
