// Copyright @Radolyn, 2026
#pragma once

#include "ui/widgets/buttons.h"

#include <QtGui/QColor>

namespace TfUi {

enum class GhostGlyph {
	Ghost,
	Queue,
};

/// Draws the ghost glyphs shared by the top-bar buttons and the compose field
/// hint. Vector painting keeps them crisp at any scale without icon assets.
void PaintGhost(
	QPainter &p,
	const QRectF &box,
	const QColor &color,
	bool crossed = false);

void PaintGhostQueue(
	QPainter &p,
	const QRectF &box,
	const QColor &color);

class GhostButton final : public Ui::RippleButton {
public:
	GhostButton(
		QWidget *parent,
		const style::RippleAnimation &ripple,
		GhostGlyph glyph);

	void setActive(bool active);

protected:
	void paintEvent(QPaintEvent *e) override;

private:
	const GhostGlyph _glyph;
	bool _active = false;

};

} // namespace TfUi
