// Copyright @Radolyn, 2026

#include "tfc/features/teleforge/tf_archive_userpics_box.h"

#include "data/data_file_origin.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "data/data_user_photos.h"
#include "main/main_session.h"
#include "ui/image/image.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "window/window_session_controller.h"
#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"

#include <QFile>
#include <QPainter>

namespace TeleForge::PeerArchive {
namespace {

[[nodiscard]] QString FormatTs(int ts) {
	if (!ts) {
		return QString();
	}
	return QDateTime::fromSecsSinceEpoch(ts).toString(u"dd.MM.yyyy HH:mm"_q);
}

class UserpicViewer final : public Ui::RpWidget {
public:
	UserpicViewer(
		QWidget *parent,
		not_null<UserData*> user,
		const std::vector<UserpicEntry> &entries)
	: RpWidget(parent)
	, _user(user)
	, _entries(entries) {
		resize(320, 320);
		user->session().downloaderTaskFinished() | rpl::on_next([this] {
			if (_remote) update();
		}, lifetime());
	}

	[[nodiscard]] rpl::producer<QString> caption() const {
		return _caption.value();
	}

	void merge(const UserPhotosSlice &slice) {
		const auto selected = _entries.empty() ? 0 : _entries[_index].photoId;
		for (auto i = 0; i != slice.size(); ++i) {
			const auto id = static_cast<long long>(slice[i]);
			if (std::any_of(_entries.begin(), _entries.end(), [=](const auto &entry) {
				return entry.photoId == id;
			})) {
				continue;
			}
			const auto photo = _user->owner().photo(slice[i]);
			_entries.push_back({ .observedAt = photo->date(), .photoId = id, .fileMissing = true });
		}
		std::stable_sort(_entries.begin(), _entries.end(), [](const auto &a, const auto &b) {
			return a.observedAt > b.observedAt;
		});
		const auto it = std::find_if(_entries.begin(), _entries.end(), [=](const auto &entry) {
			return selected && entry.photoId == selected;
		});
		showIndex(it == _entries.end() ? 0 : int(it - _entries.begin()));
	}

	void showIndex(int index) {
		if (_entries.empty()) {
			_caption = u"Нет доступных аватаров"_q;
			return;
		}
		_index = std::clamp(index, 0, int(_entries.size()) - 1);
		_remote.reset();
		const auto &entry = _entries[_index];
		_image = loadAvatarMedia(_user, entry.photoId);
		if (_image.isNull() && QFile::exists(entry.localPath)) {
			_image = QImage(entry.localPath);
		}
		if (_image.isNull() && entry.photoId) {
			const auto id = static_cast<PhotoId>(entry.photoId);
			const auto photo = _user->owner().photo(id);
			if (!photo->isNull()) {
				_remote = photo->createMediaView();
				_remote->wanted(Data::PhotoSize::Large, Data::FileOriginUserPhoto(peerToUser(_user->id), id));
			}
		}
		auto parts = QStringList{
			u"Аватар %1 из %2"_q.arg(_index + 1).arg(_entries.size()),
			FormatTs(entry.observedAt),
		};
		if (entry.removed) {
			parts.push_back(u"удалён"_q);
		}
		if (_image.isNull() && entry.fileMissing) {
			parts.push_back(u"нет локальной копии"_q);
		}
		_caption = parts.join(u" · "_q);
		update();
	}

	void next() {
		showIndex(_index + 1);
	}

	void prev() {
		showIndex(_index - 1);
	}

	[[nodiscard]] bool hasMultiple() const {
		return _entries.size() > 1;
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.fillRect(rect(), st::boxBg->c);
		const auto remote = _remote ? _remote->image(Data::PhotoSize::Large) : nullptr;
		const auto &image = remote ? remote->original() : _image;
		if (image.isNull()) {
			p.setPen(st::windowSubTextFg);
			p.drawText(rect(), Qt::AlignCenter, u"Файл недоступен"_q);
		} else {
			const auto target = image.scaled(
				size(),
				Qt::KeepAspectRatio,
				Qt::SmoothTransformation);
			const auto pos = QPoint(
				(width() - target.width()) / 2,
				(height() - target.height()) / 2);
			p.drawImage(QRect(pos, target.size()), target);
		}
		if (!_entries.empty() && _entries[_index].removed) {
			const auto badge = st::menuIconDelete;
			const auto iconSize = 22;
			const auto iconPos = QPoint(width() - iconSize - 8, 8);
			p.setBrush(st::boxBg->c);
			p.setPen(Qt::NoPen);
			p.drawEllipse(
				QRect(iconPos, QSize(iconSize + 6, iconSize + 6)));
			badge.paint(
				p,
				iconPos.x() + 3,
				iconPos.y() + 3,
				width());
		}
	}

private:
	not_null<UserData*> _user;
	std::vector<UserpicEntry> _entries;
	std::shared_ptr<Data::PhotoMedia> _remote;
	int _index = 0;
	QImage _image;
	rpl::variable<QString> _caption;

};

} // namespace

void ShowArchiveUserpicsBox(
		not_null<Window::SessionController*> controller,
		not_null<UserData*> user,
		const std::vector<UserpicEntry> &userpics) {
	auto entries = userpics;

	controller->show(Box([user, entries = std::move(entries)](
			not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Архив аватаров"_q));
		box->setWidth(st::boxWideWidth);

		const auto viewer = box->addRow(
			object_ptr<UserpicViewer>(box, user, entries),
			style::margins());
		viewer->showIndex(0);

		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				viewer->caption(),
				st::boxLabel),
			st::boxRowPadding);

		const auto nav = box->addRow(
			object_ptr<Ui::RpWidget>(box));
		nav->resize(0, st::defaultBoxButton.height);

		const auto prev = Ui::CreateChild<Ui::RoundButton>(
			nav,
			rpl::single(u"←"_q),
			st::defaultBoxButton);
		const auto next = Ui::CreateChild<Ui::RoundButton>(
			nav,
			rpl::single(u"→"_q),
			st::defaultBoxButton);

		const auto layoutNav = [=] {
			const auto w = nav->width();
			const auto bw = prev->width();
			prev->move((w / 2) - bw - st::boxRowPadding.left(), 0);
			next->move((w / 2) + st::boxRowPadding.right(), 0);
			prev->setVisible(viewer->hasMultiple());
			next->setVisible(viewer->hasMultiple());
		};
		nav->widthValue() | rpl::on_next([=] { layoutNav(); }, nav->lifetime());
		layoutNav();
		UserPhotosViewer(
			&user->session(),
			{ peerToUser(user->id), user->userpicPhotoId() },
			100, 100
		) | rpl::on_next([=](const UserPhotosSlice &slice) {
			viewer->merge(slice);
			layoutNav();
		}, box->lifetime());

		prev->setClickedCallback([=] { viewer->prev(); });
		next->setClickedCallback([=] { viewer->next(); });

		box->addButton(rpl::single(u"Закрыть"_q), [=] { box->closeBox(); });
	}));
}

} // namespace TeleForge::PeerArchive
