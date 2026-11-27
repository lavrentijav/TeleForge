// Copyright @Radolyn, 2026

#include "tfc/ui/tf_ghost_button.h"

#include "styles/style_dialogs.h"
#include "styles/style_tf_icons.h"
#include "ui/painter.h"
#include "ui/style/style_core_scale.h"

#include <QtGui/QImage>
#include <QtGui/QPainterPath>

#include <cmath>

namespace TfUi {
namespace {

constexpr auto kButtonHeight = 38;
constexpr auto kGlyphSize = 22;
constexpr auto kStrikeWidth = 1.8;

[[nodiscard]] QPointF MapPoint(const QRectF &box, qreal x, qreal y) {
	return QPointF(
		box.x() + x * box.width(),
		box.y() + y * box.height());
}

[[nodiscard]] QPainterPath GhostPath(const QRectF &box) {
	auto path = QPainterPath();
	path.moveTo(MapPoint(box, 0.14, 0.94));
	path.lineTo(MapPoint(box, 0.14, 0.44));
	path.cubicTo(
		MapPoint(box, 0.14, 0.17),
		MapPoint(box, 0.37, 0.06),
		MapPoint(box, 0.50, 0.06));
	path.cubicTo(
		MapPoint(box, 0.63, 0.06),
		MapPoint(box, 0.86, 0.17),
		MapPoint(box, 0.86, 0.44));
	path.lineTo(MapPoint(box, 0.86, 0.94));
	path.lineTo(MapPoint(box, 0.74, 0.80));
	path.lineTo(MapPoint(box, 0.62, 0.94));
	path.lineTo(MapPoint(box, 0.50, 0.80));
	path.lineTo(MapPoint(box, 0.38, 0.94));
	path.lineTo(MapPoint(box, 0.26, 0.80));
	path.lineTo(MapPoint(box, 0.14, 0.94));
	path.closeSubpath();
	return path;
}

void AddEyes(QPainterPath &path, const QRectF &box) {
	const auto eye = box.width() * 0.115;
	const auto eyeY = box.y() + box.height() * 0.40;
	path.addEllipse(
		QPointF(box.x() + box.width() * 0.365, eyeY),
		eye,
		eye * 1.15);
	path.addEllipse(
		QPointF(box.x() + box.width() * 0.635, eyeY),
		eye,
		eye * 1.15);
}

} // namespace

void PaintGhost(
		QPainter &p,
		const QRectF &box,
		const QColor &color,
		bool crossed) {
	p.save();
	p.setPen(Qt::NoPen);
	p.setBrush(color);

	auto path = GhostPath(box);
	path.setFillRule(Qt::OddEvenFill);
	AddEyes(path, box);
	p.drawPath(path);

	if (crossed) {
		auto pen = QPen(color);
		pen.setWidthF(style::ConvertScale(kStrikeWidth));
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		p.drawLine(
			MapPoint(box, 0.08, 0.92),
			MapPoint(box, 0.92, 0.08));
	}
	p.restore();
}

void PaintGhostQueue(
		QPainter &p,
		const QRectF &box,
		const QColor &color) {
	p.save();
	p.setPen(Qt::NoPen);
	p.setBrush(color);

	// Ghost on the left, three shortening lines on the right: reads as
	// "queued ghost actions" rather than a plain list.
	const auto ghostBox = QRectF(
		box.x(),
		box.y(),
		box.width() * 0.62,
		box.height());
	auto path = GhostPath(ghostBox);
	path.setFillRule(Qt::OddEvenFill);
	p.drawPath(path);

	const auto lineX = ghostBox.right() + box.width() * 0.10;
	const auto lineRight = box.right();
	const auto thickness = std::max(qreal(1.5), box.height() * 0.085);
	for (auto i = 0; i != 3; ++i) {
		const auto width = lineRight - lineX
			- (i == 1 ? box.width() * 0.12 : 0.)
			- (i == 2 ? box.width() * 0.24 : 0.);
		const auto y = box.y() + box.height() * (0.30 + 0.22 * i);
		p.drawRoundedRect(
			QRectF(lineX, y, std::max(qreal(0.), width), thickness),
			thickness / 2.,
			thickness / 2.);
	}
	p.restore();
}

GhostButton::GhostButton(
	QWidget *parent,
	const style::RippleAnimation &ripple,
	GhostGlyph glyph)
: RippleButton(parent, ripple)
, _glyph(glyph) {
	resize(
		style::ConvertScale(_glyph == GhostGlyph::Queue ? 48 : 36),
		style::ConvertScale(kButtonHeight));
	setCursor(style::cur_pointer);
}

void GhostButton::setActive(bool active) {
	if (_active == active) {
		return;
	}
	_active = active;
	update();
}

void GhostButton::paintEvent(QPaintEvent *e) {
	auto p = Painter(this);
	paintRipple(p, 0, 0);

	// The designed ghost from the settings row, not a redrawn one: the same
	// glyph is used everywhere in the app.
	const auto &ghost = st::tfGhostIcon;
	const auto top = (height() - ghost.height()) / 2;
	if (_glyph != GhostGlyph::Queue) {
		ghost.paint(p, (width() - ghost.width()) / 2, top, width());
		return;
	}

	// Queue: the list runs under the right half of the ghost, and the part that
	// would collide with the glyph (plus a 2px halo) is cut out instead of
	// drawn over, so the two shapes stay readable.
	const auto lines = style::ConvertScale(16);
	const auto total = ghost.width() / 2 + lines;
	const auto left = (width() - total) / 2;
	const auto x1 = left + ghost.width() / 3;
	const auto x2 = left + total;

	const auto dpr = devicePixelRatioF();
	const auto imageSize = QSize(
		std::ceil(width() * dpr),
		std::ceil(height() * dpr));
	auto glyph = QImage(imageSize, QImage::Format_ARGB32_Premultiplied);
	glyph.setDevicePixelRatio(dpr);
	glyph.fill(Qt::transparent);
	{
		auto painter = QPainter(&glyph);
		ghost.paint(painter, left, top, width());
	}
	// Fill the silhouette as well as the outline: queue lines must not show
	// through the ghost's face or the gaps between its feet.
	auto silhouette = QImage(imageSize, QImage::Format_ARGB32_Premultiplied);
	silhouette.setDevicePixelRatio(dpr);
	silhouette.fill(Qt::transparent);
	for (auto y = 0; y != imageSize.height(); ++y) {
		auto first = imageSize.width();
		auto last = -1;
		for (auto x = 0; x != imageSize.width(); ++x) {
			if (qAlpha(glyph.pixel(x, y))) {
				first = std::min(first, x);
				last = x;
			}
		}
		for (auto x = first; x <= last; ++x) {
			silhouette.setPixel(x, y, qRgba(255, 255, 255, 255));
		}
	}
	auto queue = QImage(imageSize, QImage::Format_ARGB32_Premultiplied);
	queue.setDevicePixelRatio(dpr);
	queue.fill(Qt::transparent);
	{
		auto painter = QPainter(&queue);
		painter.setRenderHint(QPainter::Antialiasing);
		auto pen = QPen(st::dialogsMenuIconFg->c);
		pen.setWidthF(style::ConvertScale(1.6));
		pen.setCapStyle(Qt::RoundCap);
		painter.setPen(pen);
		const auto step = ghost.height() / 4.;
		for (auto i = 0; i != 3; ++i) {
			const auto y = top + step * (1. + i);
			painter.drawLine(QPointF(x1, y), QPointF(x2, y));
		}
		painter.setCompositionMode(QPainter::CompositionMode_DestinationOut);
		const auto halo = int(std::ceil(style::ConvertScale(2) * dpr));
		for (auto y = -halo; y <= halo; ++y) {
			for (auto x = -halo; x <= halo; ++x) {
				if (x * x + y * y <= halo * halo) {
					painter.drawImage(QPointF(x / dpr, y / dpr), silhouette);
				}
			}
		}
	}
	p.drawImage(QPoint(0, 0), queue);
	p.drawImage(QPoint(0, 0), glyph);
}

} // namespace TfUi
