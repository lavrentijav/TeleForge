// Copyright @Radolyn, 2026
#pragma once

#include "base/basic_types.h"

#include <QtCore/QByteArray>
#include <QtCore/QString>

#include <optional>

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

// Writes the salt into the own-account note (contacts.updateContactNote).
void SaveAccountSaltNote(
	not_null<Main::Session*> session,
	const QByteArray &salt,
	Fn<void(bool ok, QString error)> done);

// Reads the salt from the own-account note after a fresh full-info fetch.
// Calls `done` once; nullopt means the note is missing or not a salt note.
void LoadAccountSaltNote(
	not_null<Main::Session*> session,
	Fn<void(std::optional<QByteArray> salt)> done);

} // namespace TeleForge::Sync
