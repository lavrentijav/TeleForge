#include "tfc/features/archive/archive_hooks.h"
#include "core/application.h"
#include "tfc/features/sync/teleforge_sync.h"

#include "tfc/tf_settings.h"
#include "tfc/features/sync/teleforge_sync_crypto.h"
#include "tfc/features/sync/teleforge_sync_mysql.h"
#include "tfc/features/sync/teleforge_sync_pg.h"
#include "tfc/features/sync/teleforge_sync_rows.h"
#include "tfc/features/sync/teleforge_sync_salt.h"
#include "tfc/features/sync/teleforge_sync_transport.h"
#include "tfc/features/teleforge/teleforge_core.h"
#include "tfc/features/teleforge/teleforge_inference.h"
#include "tfc/features/teleforge/teleforge_vector_db.h"
#include "base/call_delayed.h"
#include "settings.h"
#include "logs.h"
#include "data/data_user.h"
#include "main/main_session.h"

#include <QtCore/QDir>
#include <QtCore/QCryptographicHash>
#include <QtCore/QFile>
#include <QtCore/QSaveFile>

#include <mutex>

namespace TeleForge::Sync {
namespace {

auto g_exportKey = QByteArray();
// Archive key derived from the passphrase and the account salt. The passphrase
// itself is never stored; only this key is kept, encrypted on disk.
auto g_accountKey = QByteArray();
auto g_accountKeyBinding = QByteArray();
auto g_uploadScheduled = false;
auto g_mutex = std::mutex();

[[nodiscard]] QByteArray MasterMaterial(not_null<Main::Session*> session) {
	return QByteArray::number(session->user()->id.value)
		+ session->user()->phone().toUtf8();
}

[[nodiscard]] QString ArchiveKeyPath(const QByteArray &binding = {}) {
	const auto base = cWorkingDir().isEmpty()
		? QStringLiteral(".")
		: cWorkingDir();
	return QDir::cleanPath(base + QStringLiteral("/tdata"))
		+ u'/'
		+ QStringLiteral("teleforge_sync_archive_key")
		+ (binding.isEmpty() ? QString() : u"_"_q + QString::fromLatin1(
			QCryptographicHash::hash(binding, QCryptographicHash::Sha256).toHex()));
}

// Stores the derived key next to the account binding, sealed with the field
// key of this device. Losing the file only means the passphrase is asked again.
[[nodiscard]] bool StoreArchiveKey(const QByteArray &binding, const QByteArray &key) {
	if (key.size() != 32) {
		return false;
	}
	const auto sealed = EncryptBundle(
		binding.toHex() + '\n' + key.toHex(),
		FieldCryptKey());
	auto file = QSaveFile(ArchiveKeyPath(binding));
	return !sealed.isEmpty()
		&& file.open(QIODevice::WriteOnly)
		&& file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)
		&& file.write(sealed) == sealed.size()
		&& file.commit();
}

// Returns the stored key only if it was saved for the same account.
[[nodiscard]] QByteArray LoadArchiveKey(const QByteArray &binding) {
	auto file = QFile(ArchiveKeyPath(binding));
	if (!file.exists()) {
		file.setFileName(ArchiveKeyPath()); // Legacy file is still binding-checked.
	}
	if (!file.open(QIODevice::ReadOnly)) {
		return {};
	}
	const auto opened = DecryptBundle(file.readAll(), FieldCryptKey());
	if (!opened) {
		return {};
	}
	const auto parts = opened->split('\n');
	if (parts.size() != 2 || QByteArray::fromHex(parts[0]) != binding) {
		return {};
	}
	const auto key = QByteArray::fromHex(parts[1]);
	return (key.size() == 32) ? key : QByteArray();
}

[[nodiscard]] QByteArray ArchiveKey(not_null<Main::Session*> session) {
	const auto binding = MasterMaterial(session);
	const auto lock = std::unique_lock(g_mutex);
	if (g_accountKeyBinding != binding) {
		g_accountKey.clear();
		g_accountKeyBinding = binding;
	}
	if (g_accountKey.isEmpty()) {
		g_accountKey = LoadArchiveKey(binding);
	}
	return g_accountKey;
}

[[nodiscard]] QByteArray SyncKey(not_null<Main::Session*> session) {
	const auto binding = MasterMaterial(session);
	SetLegacySyncKey(DeriveLegacySyncKey(binding));
	const auto archive = ArchiveKey(session);
	if (!archive.isEmpty()) return archive;
	const auto lock = std::unique_lock(g_mutex);
	return DeriveSyncKey(DeviceSecret(), g_exportKey, binding);
}

enum class Backend {
	TelegramChat = 0,
	Postgres = 1,
	MySql = 2,
};

[[nodiscard]] Backend SelectedBackend() {
	const auto core = LoadPersonalityCore();
	if (!core) {
		return Backend::TelegramChat;
	}
	switch (core->cloudBackend) {
	case int(Backend::Postgres): return Backend::Postgres;
	case int(Backend::MySql): return Backend::MySql;
	default: return Backend::TelegramChat;
	}
}

// Dispatches to the configured cloud backend. The local SQLite unified DB is
// always the source of truth; these are best-effort replication calls.
void BackendUpload(
		not_null<Main::Session*> session,
		const QByteArray &key,
		Fn<void(bool ok, QString error)> done) {
	const auto wrap = [done = std::move(done)](bool ok, QString error) {
		if (ok) {
			MarkSyncMigrationComplete();
		}
		if (done) {
			done(ok, std::move(error));
		}
	};
	switch (SelectedBackend()) {
	case Backend::Postgres:
		RunPgUpload(session, key, ArchiveKey(session), wrap);
		return;
	case Backend::MySql:
		RunMySqlUpload(session, key, wrap);
		return;
	case Backend::TelegramChat:
		RunSyncUpload(session, key, wrap);
		return;
	}
}

void BackendDownload(
		not_null<Main::Session*> session,
		const QByteArray &key,
		qint64 afterSeq,
		Fn<void(bool ok, QString error)> done) {
	switch (SelectedBackend()) {
	case Backend::Postgres:
		RunPgDownload(session, key, afterSeq, std::move(done));
		return;
	case Backend::MySql:
		RunMySqlDownload(session, key, std::move(done));
		return;
	case Backend::TelegramChat:
		RunSyncDownload(session, key, std::move(done));
		return;
	}
}

void RunUpload(not_null<Main::Session*> session) {
	const auto core = LoadPersonalityCore();
	if (!core || !core->memorySyncEnabled) {
		return;
	}
	BackendUpload(session, SyncKey(session), [](bool, QString) {});
}

// The master switch is shared by every backend, so the hint names the toggle
// instead of pretending only the Telegram channel is involved.
[[nodiscard]] QString SyncDisabledMessage() {
	return u"Синхронизация выключена. Включите «Включить синхронизацию» в настройках TeleForge → Синхронизация."_q;
}

} // namespace

void initialize() {
	// Hooks capture contacts' presence and profile changes at any moment; this is
	// where the archive module learns whom it is archiving for.
	Archive::setConfigProvider([]() -> std::optional<Archive::Config> {
		const auto core = LoadPersonalityCore();
		if (!core || !core->memorySyncEnabled
			|| core->cloudBackend != int(Backend::Postgres)) {
			return std::nullopt;
		}
		const auto session = Core::App().maybePrimarySession();
		if (!session) {
			return std::nullopt;
		}
		return PgArchiveConfig(session, ArchiveKey(session));
	});
}

void scheduleArchiveCatchUp(not_null<Main::Session*> session) {
	const auto core = LoadPersonalityCore();
	if (!core || !core->memorySyncEnabled || core->cloudBackend != int(Backend::Postgres)) return;
	const auto key = ArchiveKey(session);
	if (key.isEmpty()) return; // Explicit PG uploads report the missing key.
	RunPgArchiveUpload(session, key, [=](bool more) {
		if (more) {
			base::call_delayed(crl::time(1000), session, [=] { scheduleArchiveCatchUp(session); });
		}
	});
}

void scheduleUploadDebounced(not_null<Main::Session*> session) {
	const auto core = LoadPersonalityCore();
	if (!core || !core->memorySyncEnabled) {
		return;
	}
	// Remote databases take concurrent writes and the server resolves ordering
	// itself, so a short 10-second window is enough to batch a burst of
	// messages into one transaction. Only the Telegram-chat backend needs heavy
	// debouncing (10 minutes) to avoid flooding the channel and hitting limits.
	const auto delay = (SelectedBackend() == Backend::TelegramChat)
		? crl::time(600000)
		: crl::time(10000);
	{
		const auto lock = std::unique_lock(g_mutex);
		if (g_uploadScheduled) {
			return;
		}
		g_uploadScheduled = true;
	}
	base::call_delayed(delay, session, [=] {
		{
			const auto lock = std::unique_lock(g_mutex);
			g_uploadScheduled = false;
		}
		RunUpload(session);
	});
}

void syncNow(not_null<Main::Session*> session, Fn<void(QString message)> done) {
	const auto core = LoadPersonalityCore();
	if (!core || !core->memorySyncEnabled) {
		if (done) {
			done(SyncDisabledMessage());
		}
		return;
	}
	const auto key = SyncKey(session);
	BackendUpload(session, key, [=](bool ok, QString error) {
		if (!ok) {
			if (done) {
				done(error.isEmpty()
					? u"Не удалось выполнить синхронизацию."_q
					: error);
			}
			return;
		}
		BackendDownload(session, key, 0, [=](bool applied, QString derr) {
			TfSettings::load();
			ApplyEndpointsFromStorage();
			if (done) {
				done(applied
					? u"Синхронизация завершена."_q
					: (derr.isEmpty()
						? u"Не удалось загрузить данные синхронизации."_q
						: u"Загрузка: "_q + derr));
			}
		});
	});
}

void uploadNow(
		not_null<Main::Session*> session,
		Fn<void(QString message)> done,
		Fn<void(int done, int total)> onProgress) {
	const auto core = LoadPersonalityCore();
	if (!core || !core->memorySyncEnabled) {
		if (done) {
			done(SyncDisabledMessage());
		}
		return;
	}
	const auto key = SyncKey(session);
	const auto wrap = [=](bool ok, QString error) {
		if (done) {
			done(ok
				? u"Локальная база выгружена в реляционное хранилище."_q
				: (error.isEmpty()
					? u"Не удалось выгрузить базу."_q
					: error));
		}
	};
	switch (SelectedBackend()) {
	case Backend::Postgres:
		RunPgUpload(session, key, ArchiveKey(session), wrap, onProgress);
		return;
	case Backend::MySql:
		RunMySqlUpload(session, key, wrap, onProgress);
		return;
	case Backend::TelegramChat:
		RunSyncUpload(session, key, wrap);
		return;
	}
}

void ensureSyncChat(
		not_null<Main::Session*> session,
		Fn<void(bool ok, QString message)> done) {
	const auto core = LoadPersonalityCore();
	if (!core || !core->memorySyncEnabled) {
		if (done) {
			done(false, SyncDisabledMessage());
		}
		return;
	}
	// The private channel only backs the Telegram provider. With a relational
	// database selected the channel would be an unused artefact, so the call
	// reports success without touching the account.
	if (SelectedBackend() != Backend::TelegramChat) {
		if (done) {
			done(true, QString());
		}
		return;
	}
	EnsureSyncChannel(session, [=](bool ok, QString error) {
		if (done) {
			done(ok, ok
				? u"Чат синхронизации готов."_q
				: (error.isEmpty()
					? u"Не удалось создать чат синхронизации."_q
					: error));
		}
	});
}

void tryDownloadOnStartup(not_null<Main::Session*> session) {
	const auto core = LoadPersonalityCore();
	if (!core || !core->memorySyncEnabled) {
		return;
	}
	BackendDownload(session, SyncKey(session), 0, [=](bool, QString) {
		TfSettings::load();
		ApplyEndpointsFromStorage();
	});
}

void checkRemoteFreshness(
		not_null<Main::Session*> session,
		Fn<void(bool stale, QString error)> done) {
	const auto core = LoadPersonalityCore();
	if (!core || !core->memorySyncEnabled) {
		if (done) {
			done(false, QString());
		}
		return;
	}
	const auto key = SyncKey(session);
	const auto localSeq = VectorDb::KnownRemoteSeq();
	const auto download = [=](bool stale, QString stampError) {
		BackendDownload(session, key, 0, [=](bool ok, QString error) {
			TfSettings::load();
			ApplyEndpointsFromStorage();
			if (done) {
				done(stale, ok ? stampError : error);
			}
		});
	};
	if (core->cloudBackend != int(Backend::Postgres)) {
		download(false, {});
		return;
	}
	scheduleArchiveCatchUp(session);
	PgFetchRemoteStamp(session, [=](
			bool ok,
			QString sha256,
			qint64,
			qint64 remoteSeq,
			QString error) {
		// The server counter is authoritative: nothing to pull when it has not
		// moved, and only rows with a greater counter are downloaded otherwise.
		if (ok && remoteSeq <= localSeq) {
			if (done) {
				done(false, error);
			}
			return;
		}
		RunPgDownload(session, key, localSeq, [=](
				bool applied,
				QString downloadError) {
			if (applied && ok) {
				VectorDb::SetKnownRemoteSeq(remoteSeq);
				if (!sha256.isEmpty()) {
					VectorDb::SetKnownRemoteHash(sha256);
				}
			}
			TfSettings::load();
			ApplyEndpointsFromStorage();
			if (done) {
				done(remoteSeq > localSeq, applied ? error : downloadError);
			}
		});
	});
}

void recoverArchiveToStaging(
		not_null<Main::Session*> session,
		Fn<void(bool ok, QString message)> done) {
	if (SelectedBackend() != Backend::Postgres) {
		if (done) done(false, u"Select and save the PostgreSQL connection first."_q);
		return;
	}
	// Do not use SyncKey: it can fall back to a device-derived key.
	RunPgArchiveRecovery(session, ArchiveKey(session), std::move(done));
}

void setExportKey(const QByteArray &key) {
	const auto lock = std::unique_lock(g_mutex);
	g_exportKey = key;
}

void setArchivePassphrase(
		not_null<Main::Session*> session,
		const QByteArray &passphrase,
		Fn<void(bool ok, QString error)> done) {
	const auto binding = MasterMaterial(session);
	const auto activate = [=](const QByteArray &salt) {
		const auto key = DeriveAccountKey(passphrase, salt);
		{
			const auto lock = std::unique_lock(g_mutex);
			if (!StoreArchiveKey(binding, key)) {
				return false;
			}
			g_accountKey = key;
			g_accountKeyBinding = binding;
		}
		ForgetUploadedRows();
		scheduleArchiveCatchUp(session);
		return true;
	};
	const auto storageError = QStringLiteral("Could not save the archive key on this device.");
	LoadCloudBootstrapNote(session, [=](BootstrapNoteResult note) {
		if (note.reference) {
			const auto salt = QByteArray::fromHex(QByteArray::fromStdString(note.reference->saltHex));
			const auto ok = activate(salt);
			if (done) {
				done(ok, ok ? QString() : storageError);
			}
			return;
		}
		if (note.status != BootstrapNoteStatus::Missing) {
			if (done) done(false, note.status == BootstrapNoteStatus::RequestFailed
				? u"Could not read the archive note from Telegram. Try again."_q
				: u"The account note is already in use or its format is unsupported."_q);
			return;
		}
		// First device for this account: create the salt and publish it.
		const auto salt = GenerateAccountSalt();
		if (salt.isEmpty()) {
			if (done) {
				done(false, QStringLiteral("Could not generate the archive salt."));
			}
			return;
		}
		SaveAccountSaltNote(session, salt, [=](bool ok, QString error) {
			if (ok && !activate(salt)) {
				ok = false;
				error = storageError;
			}
			if (done) {
				done(ok, std::move(error));
			}
		});
	});
}

} // namespace TeleForge::Sync
