// Copyright @Radolyn, 2026

#include "tfc/features/teleforge/tf_archive_users_box.h"

#include "data/data_peer_id.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "main/main_session.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/style/style_core_scale.h"
#include "window/window_session_controller.h"
#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

#include <QFile>
#include <QPainter>
#include <QPainterPath>
#include <QStringList>
#include <QTimer>

#include <map>
#include <utility>

namespace TeleForge::PeerArchive {
namespace {

constexpr auto kRowHeight = 56;
constexpr auto kAvatarSize = 42;
constexpr auto kPageSize = 100;

// Decoding and downscaling once per (file, size) keeps the list smooth: the
// previous version decoded a full-size image in every row constructor and
// scaled it again on every repaint. The cache is bounded because the archive
// can list hundreds of thousands of peers and every entry would otherwise
// stay resident forever.
[[nodiscard]] const QPixmap *CachedUserpic(const QString &path, int size) {
	static auto cache = std::map<std::pair<QString, int>, QPixmap>();
	constexpr auto kMaxCached = 2000;
	const auto key = std::make_pair(path, size);
	auto i = cache.find(key);
	if (i == cache.end()) {
		const auto image = QImage(path);
		if (image.isNull()) {
			return nullptr;
		}
		if (int(cache.size()) >= kMaxCached) {
			cache.clear();
		}
		i = cache.emplace(
			key,
			QPixmap::fromImage(image.scaled(
				size,
				size,
				Qt::KeepAspectRatioByExpanding,
				Qt::SmoothTransformation))).first;
	}
	return &i->second;
}

class ArchivedUserListRow final : public Ui::RippleButton {
public:
	ArchivedUserListRow(
		QWidget *parent,
		const ArchivedUserRow &row)
	: RippleButton(parent, st::defaultRippleAnimation)
	, _row(row) {
		resize(0, style::ConvertScale(kRowHeight));
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.fillRect(rect(), st::boxBg->c);

		const auto left = st::boxRowPadding.left();
		const auto avatarSize = style::ConvertScale(kAvatarSize);
		const auto avatarRect = QRect(
			left,
			(height() - avatarSize) / 2,
			avatarSize,
			avatarSize);

		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawEllipse(avatarRect);

		if (!_row.userpicPath.isEmpty()) {
			if (const auto scaled = CachedUserpic(_row.userpicPath, avatarSize)) {
				p.save();
				QPainterPath clip;
				clip.addEllipse(avatarRect);
				p.setClipPath(clip);
				const auto pos = QPoint(
					avatarRect.x() + (avatarRect.width() - scaled->width()) / 2,
					avatarRect.y() + (avatarRect.height() - scaled->height()) / 2);
				p.drawPixmap(pos, *scaled);
				p.restore();
				_gotAvatar = true;
			} else {
				_gotAvatar = false;
			}
		}
		if (!_gotAvatar) {
			p.setPen(st::windowSubTextFg);
			const auto letter = _row.displayName.isEmpty()
				? u"?"_q
				: _row.displayName.left(1).toUpper();
			p.drawText(avatarRect, Qt::AlignCenter, letter);
		}

		if (_row.deletedUserpics > 0) {
			const auto badge = st::menuIconDelete;
			const auto iconSize = style::ConvertScale(16);
			const auto pad = style::ConvertScale(2);
			const auto iconPos = QPoint(
				avatarRect.right() - iconSize + pad,
				avatarRect.bottom() - iconSize + pad);
			p.setBrush(st::boxBg->c);
			p.setPen(Qt::NoPen);
			p.drawEllipse(
				QRect(iconPos, QSize(iconSize + pad * 2, iconSize + pad * 2)));
			badge.paint(
				p,
				iconPos.x() + pad,
				iconPos.y() + pad,
				width());
		}

		const auto textLeft = avatarRect.right() + st::boxRowPadding.left();
		const auto textWidth = width() - textLeft - st::boxRowPadding.right();
		const auto titleRect = QRect(
			textLeft,
			(height() / 2) - st::boxLabel.style.font->height,
			textWidth,
			st::boxLabel.style.font->height);
		const auto subtitleRect = QRect(
			textLeft,
			height() / 2,
			textWidth,
			st::boxLabel.style.font->height);

		p.setPen(st::boxTextFg);
		p.setFont(st::boxLabel.style.font);
		p.drawText(
			titleRect,
			Qt::AlignLeft | Qt::AlignVCenter,
			_row.displayName);

		p.setPen(st::windowSubTextFg);
		p.drawText(
			subtitleRect,
			Qt::AlignLeft | Qt::AlignVCenter,
			_row.subtitle);

		RippleButton::paintRipple(p, 0, 0);
	}

private:
	ArchivedUserRow _row;
	bool _gotAvatar = false;
};

[[nodiscard]] QString FormatCountLabel(
		const QString &query,
		int count) {
	if (query.trimmed().isEmpty()) {
		return u"Всего: %1"_q.arg(count);
	}
	return u"Найдено: %1"_q.arg(count);
}

[[nodiscard]] int RebuildList(
		not_null<Ui::VerticalLayout*> list,
		not_null<Ui::FlatLabel*> counter,
		not_null<Window::SessionController*> controller,
		const QString &query,
		int limit) {
	const auto page = searchArchivedUsers(&controller->session(), query, limit);
	counter->setText(FormatCountLabel(query, page.total));
	while (list->count() > 0) {
		delete list->widgetAt(0);
	}
	if (page.rows.empty()) {
		list->add(
			object_ptr<Ui::FlatLabel>(
				list,
				rpl::single(query.isEmpty()
					? u"Архив пуст. Включите «Архив пользователей» и подождите сбор данных."_q
					: u"Ничего не найдено."_q),
				st::boxLabel),
			st::boxRowPadding);
		return 0;
	}
	for (const auto &row : page.rows) {
		const auto button = list->add(
			object_ptr<ArchivedUserListRow>(list, row));
		button->setClickedCallback([=] {
			const auto peerId = DeserializePeerId(
				static_cast<quint64>(row.peerId));
			const auto peer = controller->session().data().peer(peerId);
			const auto user = peer ? peer->asUser() : nullptr;
			if (!user) {
				controller->showToast(
					u"Пользователь не загружен в этом клиенте."_q);
				return;
			}
			controller->showPeerInfo(user);
		});
	}
	return page.total;
}

} // namespace

void ShowArchiveUsersBox(
		not_null<Window::SessionController*> controller) {
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Архив пользователей"_q));
		box->setWidth(st::boxWideWidth);
		box->setMaxHeight(st::boxMaxListHeight);

		const auto search = box->addRow(
			object_ptr<Ui::InputField>(
				box,
				st::defaultInputField,
				Ui::InputField::Mode::SingleLine,
				rpl::single(u"Поиск по имени, @username, био…"_q),
				TextWithTags{}),
			st::boxRowPadding);

		const auto counter = box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				rpl::single(QString()),
				st::boxDividerLabel),
			st::boxRowPadding);

		const auto list = box->addRow(
			object_ptr<Ui::VerticalLayout>(box));

		const auto shown = std::make_shared<int>(kPageSize);
		const auto more = box->addRow(
			object_ptr<Ui::SettingsButton>(
				box,
				rpl::single(u"Показать ещё"_q),
				st::settingsButtonNoIcon));

		const auto refill = [=] {
			const auto total = RebuildList(
				list,
				counter,
				controller,
				search->getLastText(),
				*shown);
			more->setVisible(total > *shown);
		};
		more->setClickedCallback([=] {
			*shown += kPageSize;
			refill();
		});

		// Typing used to rebuild the whole list on every keystroke, each rebuild
		// walking the database per user. 200 ms of debounce plus the in-memory
		// snapshot keeps it instant.
		auto *delay = new QTimer(box);
		delay->setSingleShot(true);
		delay->setInterval(200);
		QObject::connect(delay, &QTimer::timeout, box, [=] {
			*shown = kPageSize;
			refill();
		});

		refill();

		search->changes(
		) | rpl::on_next([=] { delay->start(); }, search->lifetime());

		box->addButton(rpl::single(u"Закрыть"_q), [=] { box->closeBox(); });
		box->setFocusCallback([=] { search->setFocusFast(); });
	}));
}

} // namespace TeleForge::PeerArchive
