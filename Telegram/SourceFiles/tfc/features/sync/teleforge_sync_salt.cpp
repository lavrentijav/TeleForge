// Copyright @Radolyn, 2026
#include "tfc/features/sync/teleforge_sync_salt.h"

#include "apiwrap.h"
#include "data/data_changes.h"
#include "data/data_session.h"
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
	const auto text = note.trimmed();
	if (!text.startsWith(kNotePrefix)) {
		return std::nullopt;
	}
	const auto salt = QByteArray::fromHex(
		text.mid(kNotePrefix.size()).toLatin1());
	if (salt.size() != kSaltSize) {
		return std::nullopt;
	}
	return salt;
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
	)).done([=] {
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

void LoadAccountSaltNote(
		not_null<Main::Session*> session,
		Fn<void(std::optional<QByteArray> salt)> done) {
	const auto user = session->user();
	if (const auto salt = ParseSaltNote(user->note().text)) {
		if (done) {
			done(salt);
		}
		return;
	}
	const auto lifetime = std::make_shared<rpl::lifetime>();
	session->changes().peerUpdates(
		user,
		Data::PeerUpdate::Flag::FullInfo
	) | rpl::take(1) | rpl::on_next([=] {
		lifetime->destroy();
		if (done) {
			done(ParseSaltNote(user->note().text));
		}
	}, *lifetime);
	session->api().requestFullPeer(user);
}

} // namespace TeleForge::Sync
