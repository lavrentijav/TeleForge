// Copyright @Radolyn, 2026
#include "tfc/features/sync/teleforge_sync_salt.h"

#include "apiwrap.h"
#include "data/data_user.h"
#include "main/main_session.h"
#include "mtproto/sender.h"

#include <openssl/rand.h>

namespace TeleForge::Sync {
namespace {

constexpr auto kSaltSize = 16;
const auto kNotePrefix = QStringLiteral("TFSALT1:");

} // namespace

QByteArray GenerateAccountSalt() {
	auto salt = QByteArray(kSaltSize, Qt::Uninitialized);
	return (RAND_bytes(reinterpret_cast<unsigned char*>(salt.data()), kSaltSize) == 1)
		? salt
		: QByteArray();
}

QString SaltNoteText(const QByteArray &salt) {
	return kNotePrefix + QString::fromLatin1(salt.toHex());
}

std::optional<QByteArray> ParseSaltNote(const QString &note) {
	const auto parsed = BootstrapNote::Parse(note.trimmed().toLatin1().toStdString());
	return parsed
		? std::optional(QByteArray::fromHex(QByteArray::fromStdString(parsed->saltHex)))
		: std::nullopt;
}

void LoadCloudBootstrapNote(
		not_null<Main::Session*> session,
		Fn<void(BootstrapNoteResult)> done) {
	session->api().request(MTPusers_GetFullUser(
		session->user()->inputUser()
	)).done([=](const MTPusers_UserFull &result) {
		if (!done) return;
		const auto text = result.match([](const MTPDusers_userFull &full) {
			return full.vfull_user().match([](const MTPDuserFull &data) {
				const auto note = data.vnote();
				return note ? qs(note->data().vtext()).trimmed() : QString();
			});
		});
		auto parsed = BootstrapNote::Parse(text.toLatin1().toStdString());
		const auto status = parsed
			? (parsed->messageId ? BootstrapNoteStatus::Linked : BootstrapNoteStatus::Legacy)
			: (text.isEmpty() ? BootstrapNoteStatus::Missing : BootstrapNoteStatus::Unrecognized);
		done({ status, std::move(parsed) });
	}).fail([=](const MTP::Error &) {
		if (done) done({ BootstrapNoteStatus::RequestFailed, std::nullopt });
	}).send();
}

void SaveAccountSaltNote(
		not_null<Main::Session*> session,
		const QByteArray &salt,
		Fn<void(bool ok, QString error)> done) {
	const auto user = session->user();
	const auto text = SaltNoteText(salt);
	const auto existing = user->note().text.trimmed();
	if (!existing.isEmpty() && existing != text) {
		if (done) {
			done(false, u"Заметка уже занята; соль не была сохранена, чтобы не перезаписать её."_q);
		}
		return;
	}
	session->api().request(MTPcontacts_UpdateContactNote(
		user->inputUser(),
		MTP_textWithEntities(
			MTP_string(text.toStdString()),
			MTP_vector<MTPMessageEntity>())
	)).done([=](const MTPBool &result) {
		if (!mtpIsTrue(result)) {
			if (done) done(false, u"Telegram did not save the archive note."_q);
			return;
		}
		user->setNote(TextWithEntities{ text });
		if (done) {
			done(true, QString());
		}
	}).fail([=](const MTP::Error &error) {
		if (done) {
			done(false, error.description());
		}
	}).send();
}


} // namespace TeleForge::Sync
