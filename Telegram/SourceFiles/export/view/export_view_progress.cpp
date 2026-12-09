/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "export/view/export_view_progress.h"
#include "export/export_manager.h"

#include <QtCore/QCoreApplication>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QLabel>
#include <QtWidgets/QToolButton>
#include <QtWidgets/QProgressBar>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QVBoxLayout>

#include "ui/effects/animations.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/scroll_area.h"
#include "ui/widgets/buttons.h"
#include "ui/wrap/fade_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "lang/lang_keys.h"
#include "styles/style_export.h"
#include "styles/style_widgets.h"

namespace Export {
namespace View {
namespace {

QString ExportProgressNotice() {
	return QCoreApplication::translate("ExportProgress",
		"Closing this window keeps the export running. Pending chats are saved "
		"when you quit. An active export can resume only if it has a supported "
		"JSON checkpoint.");
}

constexpr auto kQueueHeight = 44;
constexpr auto kQueueListHeight = 95;
constexpr auto kMediaHeight = 124;

void SetSectionVisible(Ui::FixedHeightWidget *section, bool visible, int height) {
	section->resize(section->width(), visible ? height : 0);
	section->setVisible(visible);
}

constexpr auto kShowSkipFileTimeout = 5 * crl::time(1000);

} // namespace

class ProgressWidget::Row : public Ui::RpWidget {
public:
	Row(QWidget *parent, Content::Row &&data);

	void updateData(Content::Row &&data);

protected:
	int resizeGetHeight(int newWidth) override;

	void paintEvent(QPaintEvent *e) override;

private:
	struct Instance {
		base::unique_qptr<Ui::FadeWrap<Ui::FlatLabel>> label;
		base::unique_qptr<Ui::FadeWrap<Ui::FlatLabel>> info;

		float64 value = 0.;
		Ui::Animations::Simple progress;

		bool hiding = true;
		Ui::Animations::Simple opacity;
	};

	void fillCurrentInstance();
	void hideCurrentInstance();
	void setInstanceProgress(Instance &instance, float64 progress);
	void toggleInstance(Instance &data, bool shown);
	void instanceOpacityCallback(base::weak_qptr<Ui::FlatLabel> label);
	void removeOldInstance(base::weak_qptr<Ui::FlatLabel> label);
	void paintInstance(QPainter &p, const Instance &data);

	void updateControlsGeometry(int newWidth);
	void updateInstanceGeometry(const Instance &instance, int newWidth);

	Content::Row _data;
	Instance _current;
	std::vector<Instance> _old;

};

ProgressWidget::Row::Row(QWidget *parent, Content::Row &&data)
: RpWidget(parent)
, _data(std::move(data)) {
	fillCurrentInstance();
}

void ProgressWidget::Row::updateData(Content::Row &&data) {
	const auto wasId = _data.id;
	const auto nowId = data.id;
	_data = std::move(data);
	if (nowId.isEmpty()) {
		hideCurrentInstance();
	} else if (wasId.isEmpty()) {
		fillCurrentInstance();
	} else {
		_current.label->entity()->setText(_data.label);
		_current.info->entity()->setText(_data.info);
		setInstanceProgress(_current, _data.progress);
		if (nowId != wasId) {
			_current.progress.stop();
		}
	}
	resizeToWidth(width());
	update();
}

void ProgressWidget::Row::fillCurrentInstance() {
	_current.label = base::make_unique_q<Ui::FadeWrap<Ui::FlatLabel>>(
		this,
		object_ptr<Ui::FlatLabel>(
			this,
			_data.label,
			st::exportProgressLabel));
	_current.info = base::make_unique_q<Ui::FadeWrap<Ui::FlatLabel>>(
		this,
		object_ptr<Ui::FlatLabel>(
			this,
			_data.info,
			st::exportProgressInfoLabel));
	_current.label->hide(anim::type::instant);
	_current.info->hide(anim::type::instant);

	setInstanceProgress(_current, _data.progress);
	toggleInstance(_current, true);
	if (_data.id == "main") {
		_current.opacity.stop();
		_current.label->finishAnimating();
		_current.info->finishAnimating();
	}
}

void ProgressWidget::Row::hideCurrentInstance() {
	if (!_current.label) {
		return;
	}
	setInstanceProgress(_current, 1.);
	toggleInstance(_current, false);
	_old.push_back(std::move(_current));
}

void ProgressWidget::Row::setInstanceProgress(
		Instance &instance,
		float64 progress) {
	if (_current.value < progress) {
		_current.progress.start(
			[=] { update(); },
			_current.value,
			progress,
			st::exportProgressDuration,
			anim::sineInOut);
	} else if (_current.value > progress) {
		_current.progress.stop();
	}
	_current.value = progress;
}

void ProgressWidget::Row::toggleInstance(Instance &instance, bool shown) {
	Expects(instance.label != nullptr);

	if (instance.hiding != shown) {
		return;
	}
	const auto label = base::make_weak(instance.label->entity());
	instance.opacity.start(
		[=] { instanceOpacityCallback(label); },
		shown ? 0. : 1.,
		shown ? 1. : 0.,
		st::exportProgressDuration);
	instance.hiding = !shown;
	_current.label->toggle(shown, anim::type::normal);
	_current.info->toggle(shown, anim::type::normal);
}

void ProgressWidget::Row::instanceOpacityCallback(
		base::weak_qptr<Ui::FlatLabel> label) {
	update();
	const auto i = ranges::find(_old, label, [](const Instance &instance) {
		return base::make_weak(instance.label->entity());
	});
	if (i != end(_old) && i->hiding && !i->opacity.animating()) {
		crl::on_main(this, [=] {
			removeOldInstance(label);
		});
	}
}

void ProgressWidget::Row::removeOldInstance(
		base::weak_qptr<Ui::FlatLabel> label) {
	const auto i = ranges::find(_old, label, [](const Instance &instance) {
		return base::make_weak(instance.label->entity());
	});
	if (i != end(_old)) {
		_old.erase(i);
	}
}

int ProgressWidget::Row::resizeGetHeight(int newWidth) {
	updateControlsGeometry(newWidth);
	return _data.id.isEmpty() ? 0 : st::exportProgressRowHeight;
}

void ProgressWidget::Row::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	const auto thickness = st::exportProgressWidth;
	const auto top = height() - thickness;
	p.fillRect(0, top, width(), thickness, st::shadowFg);

	for (const auto &instance : _old) {
		paintInstance(p, instance);
	}
	paintInstance(p, _current);
}

void ProgressWidget::Row::paintInstance(QPainter &p, const Instance &data) {
	const auto opacity = data.opacity.value(data.hiding ? 0. : 1.);

	if (!opacity) {
		return;
	}
	p.setOpacity(opacity);

	const auto thickness = st::exportProgressWidth;
	const auto top = height() - thickness;
	const auto progress = data.progress.value(data.value);
	const auto till = int(base::SafeRound(progress * width()));
	if (till > 0) {
		p.fillRect(0, top, till, thickness, st::exportProgressFg);
	}
	if (till < width()) {
		const auto left = width() - till;
		p.fillRect(till, top, left, thickness, st::exportProgressBg);
	}
}

void ProgressWidget::Row::updateControlsGeometry(int newWidth) {
	updateInstanceGeometry(_current, newWidth);
	for (const auto &instance : _old) {
		updateInstanceGeometry(instance, newWidth);
	}
}

void ProgressWidget::Row::updateInstanceGeometry(
		const Instance &instance,
		int newWidth) {
	if (!instance.label) {
		return;
	}
	instance.info->resizeToNaturalWidth(newWidth);
	instance.label->resizeToWidth(newWidth - instance.info->width());
	instance.info->moveToRight(0, 0, newWidth);
	instance.label->moveToLeft(0, 0, newWidth);
}

ProgressWidget::ProgressWidget(
	QWidget *parent,
	rpl::producer<Content> content)
: RpWidget(parent)
, _fileShowSkipTimer([=] { _skipFile->show(anim::type::normal); }) {
	const auto scroll = Ui::CreateChild<Ui::ScrollArea>(this);
	_body = scroll->setOwnedWidget(object_ptr<Ui::VerticalLayout>(scroll));
	const auto padding = st::exportProgressRowPadding;
	const auto horizontal = style::margins(padding.left(), 0, padding.right(), 0);

	_queueWrap = _body->add(object_ptr<Ui::FixedHeightWidget>(_body.data(), 0), horizontal);
	auto queueLayout = new QVBoxLayout(_queueWrap);
	queueLayout->setSizeConstraint(QLayout::SetNoConstraint);
	queueLayout->setContentsMargins(0, 0, 0, 0);
	_queueProgress = new QProgressBar(_queueWrap);
	_queueToggle = new QToolButton(_queueWrap);
	_queueToggle->setCheckable(true);
	_queueToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	_queueToggle->setArrowType(Qt::RightArrow);
	queueLayout->addWidget(_queueToggle);
	_queueProgress->setTextVisible(false);
	_queueProgress->setFixedHeight(10);
	queueLayout->addWidget(_queueProgress);
	_queueListWrap = _body->add(
		object_ptr<Ui::FixedHeightWidget>(_body.data(), 0), horizontal);
	auto listLayout = new QVBoxLayout(_queueListWrap);
	listLayout->setContentsMargins(0, 0, 0, 0);
	_queueList = new QListWidget(_queueListWrap);
	connect(_queueToggle, &QToolButton::toggled, this, [=](bool expanded) {
		_queueToggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
		SetSectionVisible(_queueListWrap,
			expanded && _queueProgress->maximum() > 1, kQueueListHeight);
	});
	_queueList->setSelectionMode(QAbstractItemView::SingleSelection);
	_queueList->setDragDropMode(QAbstractItemView::InternalMove);
	_queueList->setDefaultDropAction(Qt::MoveAction);
	_queueList->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
	_queueList->setToolTip(u"Drag waiting chats to reorder the export queue"_q);
	listLayout->addWidget(_queueList);
	_queueListWrap->hide();
	_queueWrap->hide();

	_mediaWrap = _body->add(object_ptr<Ui::FixedHeightWidget>(_body.data(), 0), horizontal);
	auto mediaLayout = new QVBoxLayout(_mediaWrap);
	mediaLayout->setContentsMargins(0, 0, 0, 0);
	auto mediaScroll = new QScrollArea(_mediaWrap);
	mediaScroll->setWidgetResizable(true);
	mediaScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
	mediaScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	auto media = new QWidget();
	auto bars = new QVBoxLayout(media);
	bars->setContentsMargins(4, 4, 4, 4);
	for (auto i = 0; i != 32; ++i) {
		auto label = new QLabel(media);
		label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
		label->hide();
		bars->addWidget(label);
		_mediaLabels.push_back(label);
		auto bar = new QProgressBar(media);
		bar->setTextVisible(false);
		bar->setFixedHeight(10);
		bar->hide();
		bars->addWidget(bar);
		_mediaBars.push_back(bar);
	}
	bars->addStretch();
	mediaScroll->setWidget(media);
	mediaLayout->addWidget(mediaScroll);
	_mediaWrap->hide();

	auto skipFileWrap = _body->add(object_ptr<Ui::FixedHeightWidget>(
		_body.data(),
		st::defaultLinkButton.font->height + st::exportProgressRowSkip));
	_skipFile = base::make_unique_q<Ui::FadeWrap<Ui::LinkButton>>(
		skipFileWrap,
		object_ptr<Ui::LinkButton>(
			this,
			tr::lng_export_skip_file(tr::now),
			st::defaultLinkButton));
	_skipFile->hide(anim::type::instant);
	_skipFile->moveToLeft(st::exportProgressRowPadding.left(), 0);

	_about = _body->add(
		object_ptr<Ui::FlatLabel>(
			this,
			ExportProgressNotice(),
			st::exportAboutLabel),
		st::exportAboutPadding);

	_timeLeft = _body->add(
		object_ptr<Ui::FlatLabel>(
			this,
			QString(),
			st::exportAboutLabel),
		st::exportAboutPadding);
	_timeLeft->hide();

	std::move(
		content
	) | rpl::on_next([=](Content &&content) {
		updateState(std::move(content));
	}, lifetime());

	_cancel = base::make_unique_q<Ui::RoundButton>(
		this,
		tr::lng_export_stop(),
		st::exportCancelButton);
	setupBottomButton(_cancel.get());
	const auto footerHeight = _cancel->height() + 2 * st::exportCancelBottom;
	sizeValue() | rpl::on_next([=](QSize size) {
		scroll->resize(size.width(), std::max(0, size.height() - footerHeight));
		_body->resizeToWidth(size.width());
	}, lifetime());
}

void ProgressWidget::bindQueue(
		rpl::producer<QueueViewState> queue,
		Fn<void(int, int)> move) {
	connect(_queueList->model(), &QAbstractItemModel::rowsMoved, this,
		[move = std::move(move)](const QModelIndex &, int from, int last,
				const QModelIndex &, int destination) {
			if (from == last) {
				move(from, destination > from ? destination - 1 : destination);
			}
		});
	std::move(queue) | rpl::on_next([=](const QueueViewState &state) {
		_queueProgress->setRange(0, std::max(1, state.total));
		_queueProgress->setValue(state.completed);
		_queueList->clear();
		_queueList->addItems(state.pending);
		_queueToggle->setText(u"%1 · %2 / %3"_q
			.arg(tr::lng_export_state_chats(tr::now)).arg(state.completed).arg(state.total));
		SetSectionVisible(_queueWrap, state.total > 1, kQueueHeight);
		SetSectionVisible(_queueListWrap,
			state.total > 1 && _queueToggle->isChecked(), kQueueListHeight);
	}, lifetime());
}

void ProgressWidget::updateMediaDownloads(
		const std::vector<MediaDownloadState> &downloads) {
	for (auto i = 0; i != int(_mediaBars.size()); ++i) {
		const auto bar = _mediaBars[i];
		const auto label = _mediaLabels[i];
		if (i >= int(downloads.size())) {
			bar->hide();
			label->hide();
			continue;
		}
		const auto &file = downloads[i];
		bar->setRange(0, file.total > 0 ? 1000 : 0);
		if (file.total > 0) {
			bar->setValue(int(std::clamp(double(file.ready) / file.total, 0., 1.) * 1000));
		}
		bar->setToolTip(file.name);
		label->setToolTip(file.name);
		label->setText(u"%1 · %2 · %3"_q.arg(i + 1).arg(file.name.left(30))
			.arg(file.total > 0 ? QString::number(bar->value() / 10) + '%' : u"—"_q));
		label->show();
		bar->show();
	}
	SetSectionVisible(_mediaWrap, !downloads.empty(), kMediaHeight);
}

rpl::producer<uint64> ProgressWidget::skipFileClicks() const {
	return _skipFile->entity()->clicks(
	) | rpl::map([=] { return _fileRandomId; });
}

rpl::producer<> ProgressWidget::cancelClicks() const {
	return _cancel
		? (_cancel->clicks() | rpl::to_empty)
		: (rpl::never<>() | rpl::type_erased);
}

rpl::producer<> ProgressWidget::doneClicks() const {
	return _doneClicks.events();
}

void ProgressWidget::setupBottomButton(not_null<Ui::RoundButton*> button) {
	button->show();

	sizeValue(
	) | rpl::on_next([=](QSize size) {
		button->move(
			(size.width() - button->width()) / 2,
			(size.height() - st::exportCancelBottom - button->height()));
	}, button->lifetime());
}

void ProgressWidget::updateState(Content &&content) {
	updateMediaDownloads(content.mediaDownloads);
	if (!content.rows.empty() && content.rows[0].id == Content::kDoneId) {
		showDone();
	}

	const auto done = !content.rows.empty() && content.rows[0].id == Content::kDoneId;
	auto about = done ? tr::lng_export_about_done(tr::now) : ExportProgressNotice();
	if (!content.exportDetails.isEmpty()) {
		about += '\n' + content.exportDetails;
	}
	_about->setText(about);

	if (content.timeLeft.isEmpty()) {
		_timeLeft->hide();
	} else {
		_timeLeft->setText(content.timeLeft);
		_timeLeft->show();
	}

	const auto fileRandomId = !content.rows.empty()
		? content.rows.back().randomId
		: uint64(0);
	const auto hasChat = ranges::any_of(content.rows, [](const Content::Row &row) {
		return row.id.startsWith(u"chat"_q) || row.id == u"topic"_q;
	});
	const auto wasCount = _rows.size();
	auto index = 0;
	for (auto &row : content.rows) {
		if (row.id.isEmpty() || (hasChat && row.id == u"main"_q)
			|| (row.randomId && !content.mediaDownloads.empty())) {
			continue;
		}
		if (index < _rows.size()) {
			_rows[index]->updateData(std::move(row));
		} else {
			const auto padding = st::exportProgressRowPadding;
			_rows.push_back(_body->insert(
				2 + index,
				object_ptr<Row>(_body.data(), std::move(row)),
				style::margins(padding.left(), 0, padding.right(), 0)));
			_rows.back()->show();
		}
		++index;
	}
	if (_fileRandomId != fileRandomId) {
		_fileShowSkipTimer.cancel();
		_skipFile->hide(anim::type::normal);
		_fileRandomId = fileRandomId;
		if (_fileRandomId) {
			_fileShowSkipTimer.callOnce(kShowSkipFileTimeout);
		}
	}
	for (const auto count = _rows.size(); index != count; ++index) {
		_rows[index]->updateData(Content::Row());
	}
	if (_rows.size() != wasCount) {
		_body->resizeToWidth(width());
	}
}

void ProgressWidget::showDone() {
	_cancel = nullptr;
	_skipFile->hide(anim::type::instant);
	_fileShowSkipTimer.cancel();
	_about->setText(tr::lng_export_about_done(tr::now));
	if (_timeLeft) {
		_timeLeft->hide();
	}
	_done = base::make_unique_q<Ui::RoundButton>(
		this,
		tr::lng_export_done(),
		st::exportDoneButton);
	const auto desired = std::min(
		st::exportDoneButton.style.font->width(tr::lng_export_done(tr::now))
		+ st::exportDoneButton.height
		- st::exportDoneButton.style.font->height,
		st::exportPanelSize.width() - 2 * st::exportCancelBottom);
	if (_done->width() < desired) {
		_done->setFullWidth(desired);
	}
	_done->clicks(
	) | rpl::to_empty
	| rpl::start_to_stream(_doneClicks, _done->lifetime());
	setupBottomButton(_done.get());
}

ProgressWidget::~ProgressWidget() = default;

} // namespace View
} // namespace Export
