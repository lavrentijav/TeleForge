#include "tfc/ui/ghost_online_bar.h"

#include "lang_auto.h"

#include "mainwindow.h"
#include "main/main_session.h"
#include "tfc/ui/ghost_online_warn.h"
#include "ui/widgets/buttons.h"
#include "window/window_session_controller.h"

#include "tfc/tf_settings.h"
#include "lang/lang_keys.h"
#include "ui/widgets/labels.h"
#include "ui/painter.h"
#include "styles/style_chat.h"
#include "styles/style_tf_icons.h"

namespace Ayu::GhostOnlineWarn {

GhostOnlineBar::GhostOnlineBar(
		not_null<QWidget*> parent,
		not_null<Main::Session*> session)
: _wrap(parent, object_ptr<Ui::RpWidget>(parent)) {
	_wrap.hide(anim::type::instant);

	const auto widget = _wrap.entity();
	widget->resize(0, st::historyTranslateBarHeight);
	widget->setAttribute(Qt::WA_OpaquePaintEvent);

	widget->paintRequest(
	) | rpl::on_next([=](QRect clip) {
		QPainter(widget).fillRect(clip, st::historyComposeButtonBg);
	}, widget->lifetime());

	const auto label = Ui::CreateChild<Ui::FlatLabel>(
		widget,
		tr::tf_GhostOnlineWarnBar(),
		st::historyTranslateLabel);
	const auto queue = Ui::CreateChild<Ui::LinkButton>(widget, u"Queue"_q);
	queue->setClickedCallback([=] {
		for (const auto &controller : session->windows()) {
			if (controller->widget()->window() == parent->window()) {
				showQueue(controller);
				return;
			}
		}
	});
	const auto icon = Ui::CreateChild<Ui::RpWidget>(widget);
	label->setAttribute(Qt::WA_TransparentForMouseEvents);
	icon->setAttribute(Qt::WA_TransparentForMouseEvents);
	icon->resize(st::tfGhostIcon.size());
	icon->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(icon);
		st::tfGhostIcon.paint(p, 0, 0, icon->width());
	}, icon->lifetime());

	const auto updateGeometry = [=] {
		const auto full = _wrap.width() - icon->width() - queue->width();
		const auto skip = st::semiboldFont->spacew * 2;
		const auto natural = label->textMaxWidth();
		const auto top = (widget->height() - label->height()) / 2;
		const auto available = std::max(0, full - 3 * skip);
		queue->moveToRight(skip, (widget->height() - queue->height()) / 2);
		label->resizeToWidth(std::min(natural, available));
		label->moveToLeft((full - label->width()) / 2 + icon->width(), top);
		icon->move(
			label->x() - icon->width() - skip / 2,
			(widget->height() - icon->height()) / 2);
	};

	widget->sizeValue() | rpl::on_next([=](QSize) {
		updateGeometry();
	}, lifetime());

	rpl::combine(
		TfSettings::ghost(session).ghostModeActiveValue(),
		hasQueuedActions(session)
	) | rpl::on_next([=](bool active, bool pending) {
		label->setVisible(active);
		// The banner is gone for good: the ghost state is shown by the top-bar
		// ghost button and by the tinted wallpaper, and pending actions are
		// opened from the queue button next to it.
		_wrap.hide(anim::type::instant);
	}, lifetime());
}

void GhostOnlineBar::raise() {
	_wrap.raise();
}

void GhostOnlineBar::move(int x, int y) {
	_wrap.move(x, y);
}

void GhostOnlineBar::resizeToWidth(int width) {
	_wrap.entity()->resizeToWidth(width);
}

int GhostOnlineBar::height() const {
	return _wrap.height();
}

rpl::producer<int> GhostOnlineBar::heightValue() const {
	return _wrap.heightValue();
}

void GhostOnlineBar::finishAnimating() {
	_wrap.finishAnimating();
}

} // namespace Ayu::GhostOnlineWarn
