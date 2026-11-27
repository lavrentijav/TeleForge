// Copyright @Radolyn, 2026

#include "info/profile/info_tf_peer_archive_panel.h"

#include "tfc/features/spy/exact_presence.h"
#include "tfc/features/teleforge/tf_archive_userpics_box.h"
#include "tfc/ui/settings/settings_tf_utils.h"
#include "tfc/features/teleforge/tf_peer_archive.h"
#include "tfc/features/teleforge/tf_peer_archive_scheduler.h"
#include "base/unixtime.h"
#include "data/data_peer_id.h"
#include "data/data_user.h"
#include "info/info_controller.h"
#include "main/main_session.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"
#include "styles/style_info.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"

#include <QDateTime>
#include <QFile>
#include <QGuiApplication>
#include <QLocale>

namespace Info::Profile {
namespace {

[[nodiscard]] QString FormatTs(int ts, int precisionSeconds = 60) {
	return TeleForge::PeerArchive::formatTimestampWithPrecision(
		ts,
		precisionSeconds);
}

void CopyText(not_null<Window::SessionController*> session, const QString &text) {
	if (text.isEmpty()) {
		return;
	}
	QGuiApplication::clipboard()->setText(text);
	session->showToast(u"Скопировано."_q);
}

void AddSummaryLine(
		not_null<Ui::VerticalLayout*> parent,
		const QString &label,
		const QString &value) {
	parent->add(
		object_ptr<Ui::FlatLabel>(
			parent,
			rpl::single(label),
			st::boxDividerLabel),
		st::boxRowPadding);
	parent->add(
		object_ptr<Ui::FlatLabel>(
			parent,
			rpl::single(value),
			st::boxLabel),
		style::margins(
			st::boxRowPadding.left(),
			0,
			st::boxRowPadding.right(),
			st::boxRowPadding.bottom() / 2));
}

void AddHistoryEntry(
		not_null<Ui::VerticalLayout*> parent,
		not_null<Window::SessionController*> session,
		const QString &title,
		const QString &subtitle) {
	const auto text = subtitle.isEmpty()
		? title
		: (title + u"\n"_q + subtitle);
	const auto row = parent->add(object_ptr<Ui::SettingsButton>(
		parent,
		rpl::single(text),
		st::infoSharedMediaButton));
	row->addClickHandler([=] { CopyText(session, title); });
}

void AddExpandableHistory(
		not_null<Ui::VerticalLayout*> parent,
		not_null<Window::SessionController*> session,
		const QString &title,
		const std::vector<std::pair<QString, QString>> &rows) {
	if (rows.empty()) {
		return;
	}

	const auto inner = ::Settings::AddCollapsibleArrowSection(
		parent,
		rpl::single(title),
		false).inner;

	for (const auto &[text, date] : rows) {
		AddHistoryEntry(inner, session, text, date);
	}
}

not_null<Ui::VerticalLayout*> AddCollapsibleSection(
		not_null<Ui::VerticalLayout*> parent,
		const QString &title,
		bool expandedByDefault,
		Fn<void(not_null<Ui::VerticalLayout*>)> fill) {
	const auto inner = ::Settings::AddCollapsibleArrowSection(
		parent,
		rpl::single(title),
		expandedByDefault).inner;
	fill(inner);
	return inner;
}

} // namespace

object_ptr<Ui::RpWidget> SetupPeerArchivePanel(
		not_null<Controller*> controller,
		not_null<Ui::RpWidget*> parent,
		not_null<PeerData*> peer) {
	const auto user = peer->asUser();
	if (!user || user->isSelf() || user->isServiceUser()) {
		return nullptr;
	}

	auto wrap = object_ptr<Ui::VerticalLayout>(parent);
	const auto outer = wrap.get();
	const auto session = controller->parentController();
	const auto peerStorageId = static_cast<long long>(SerializePeerId(peer->id));

	if (TeleForge::PeerArchive::archiveEnabled()) {
		TeleForge::PeerArchive::noteUserObserved(user, {
			.kind = TeleForge::PeerArchive::ObservationSource::Kind::Profile,
		});
	}

	const auto snapshot = TeleForge::PeerArchive::loadProfile(peerStorageId);

	const auto inner = ::Settings::AddCollapsibleArrowSection(
		outer,
		rpl::single(u"Архив TeleForge"_q),
		false).inner;

	Ui::AddSkip(inner);

	const auto presence = inner->add(
		object_ptr<Ui::FlatLabel>(
			inner,
			rpl::single(u"Последнее точное наблюдение: загрузка…"_q),
			st::boxLabel),
		st::boxRowPadding);
	const auto accountId = peer->session().userId().bare;
	const auto userId = peerToUser(user->id).bare;
	TeleForge::Spy::ReadLatestExactPresence(
		accountId,
		userId,
		presence,
		[=](TeleForge::Spy::ExactPresenceReadResult result) {
			if (!result.error.empty()) {
				presence->setText(u"Последнее точное наблюдение: не удалось прочитать."_q);
				return;
			}
			if (!result.observation) {
				presence->setText(u"Последнее точное наблюдение: данных нет."_q);
				return;
			}
			const auto &observation = *result.observation;
			if (observation.accountId != std::int64_t(accountId)
				|| observation.userId != std::int64_t(userId)) {
				presence->setText(u"Последнее точное наблюдение: ошибка данных."_q);
				return;
			}
			const auto format = [](std::int64_t timestamp) {
				const auto local = QDateTime::fromSecsSinceEpoch(timestamp).toLocalTime();
				return QLocale().toString(local.date(), QLocale::ShortFormat)
					+ u" "_q + local.time().toString(u"HH:mm:ss"_q)
					+ u" (местное время)"_q;
			};
			const auto text = observation.online
				? u"Последнее точное наблюдение: онлайн наблюдался %1."_q
					.arg(format(observation.observedAt))
				: u"Последнее точное наблюдение: сервер сообщил offline %1; "
					u"последний онлайн по данным сервера — %2."_q
					.arg(format(observation.observedAt), format(observation.lastOnline));
			presence->setText(result.fromPending
				? (text + u" На момент чтения запись ожидала сохранения."_q)
				: text);
		});

	AddCollapsibleSection(inner, u"Сводка"_q, false, [&](
			not_null<Ui::VerticalLayout*> section) {
		const auto firstContext = [&] {
			if (!snapshot.firstChatId) {
				return QString();
			}
			const auto source = snapshot.firstSource.isEmpty()
				? u"?"_q
				: snapshot.firstSource;
			if (snapshot.firstMessageId) {
				return u"чат "_q
					+ QString::number(snapshot.firstChatId)
					+ u", msg "_q
					+ QString::number(snapshot.firstMessageId)
					+ u" ("_q
					+ source
					+ u')';
			}
			return u"чат "_q
				+ QString::number(snapshot.firstChatId)
				+ u" ("_q
				+ source
				+ u')';
		}();
		AddSummaryLine(section, u"Первое появление"_q, FormatTs(snapshot.firstSeenAt));
		if (!firstContext.isEmpty()) {
			AddSummaryLine(section, u"Контекст"_q, firstContext);
		}
		AddSummaryLine(section, u"Последнее"_q, FormatTs(snapshot.lastSeenAt));
		AddSummaryLine(
			section,
			u"Общих чатов (вы в них)"_q,
			QString::number(snapshot.sharedGroupsCount));
	});

	auto usernames = std::vector<std::pair<QString, QString>>();
	for (const auto &entry : snapshot.usernames) {
		usernames.push_back({
			u'@' + entry.username,
			FormatTs(entry.observedAt),
		});
	}
	AddExpandableHistory(
		inner,
		session,
		usernames.size()
			? u"Юзернеймы, %1"_q.arg(usernames.size())
			: u"Юзернеймы"_q,
		usernames);

	auto names = std::vector<std::pair<QString, QString>>();
	for (const auto &entry : snapshot.names) {
		names.push_back({
			entry.firstName + ' ' + entry.lastName,
			FormatTs(entry.observedAt),
		});
	}
	AddExpandableHistory(
		inner,
		session,
		names.size() ? u"Имена, %1"_q.arg(names.size()) : u"Имена"_q,
		names);

	auto bios = std::vector<std::pair<QString, QString>>();
	for (const auto &entry : snapshot.bios) {
		bios.push_back({
			entry.bio,
			FormatTs(entry.observedAt),
		});
	}
	AddExpandableHistory(
		inner,
		session,
		bios.size() ? u"О себе, %1"_q.arg(bios.size()) : u"О себе"_q,
		bios);


	auto existingUserpics = std::vector<TeleForge::PeerArchive::UserpicEntry>();
	existingUserpics.reserve(snapshot.userpics.size());
	for (const auto &entry : snapshot.userpics) {
		auto copy = entry;
		copy.fileMissing = !QFile::exists(entry.localPath);

		existingUserpics.push_back(copy);
	}
	{
		const auto viewBtn = inner->add(object_ptr<Ui::SettingsButton>(
			inner,
			rpl::single(u"Аватары (%1) — Просмотреть"_q.arg(existingUserpics.size())),
			st::infoSharedMediaButton));
		viewBtn->addClickHandler([=] {
			TeleForge::PeerArchive::ShowArchiveUserpicsBox(
				session,
				user,
				existingUserpics);
		});
	}

	auto chats = std::vector<std::pair<QString, QString>>();
	for (const auto &entry : snapshot.chats) {
		const auto suffix = entry.selfInChat ? u" · вы в чате"_q : QString();
		const auto icon = TeleForge::PeerArchive::chatUserpicArchivePath(entry.chatId);
		const auto iconMark = icon.isEmpty() ? QString() : u"[иконка] "_q;
		chats.push_back({
			iconMark + entry.chatTitle + suffix,
			FormatTs(entry.firstSeenAt) + u" — "_q + FormatTs(entry.lastSeenAt),
		});
	}
	AddExpandableHistory(
		inner,
		session,
		chats.size() ? u"Чаты, %1"_q.arg(chats.size()) : u"Чаты"_q,
		chats);

	const auto refresh = inner->add(object_ptr<Ui::SettingsButton>(
		inner,
		rpl::single(u"Обновить данные чатов"_q),
		st::infoSharedMediaButton));
	refresh->addClickHandler([=] {
		TeleForge::PeerArchive::refreshMembershipFromApi(
			&session->session(),
			user,
			[=] { session->showToast(u"Данные чатов обновлены."_q); });
	});

	Ui::AddSkip(inner);

	return wrap;
}

} // namespace Info::Profile
