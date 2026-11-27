// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "tfc/ui/tf_userpic.h"

#include "tfc/tf_settings.h"
#include "tfc/tf_ui_settings.h"
#include "media/streaming/media_streaming_common.h"
#include "ui/image/image_prepare.h"
#include "ui/style/style_core.h"
#include "base/algorithm.h"

#include "data/data_changes.h"
#include "data/data_peer.h"
#include "main/main_session.h"
#include "storage/localstorage.h"

#include <QCache>
#include <QDir>
#include <QFile>
#include <QImageReader>
#include <QPainter>
#include <QRectF>
#include <QSaveFile>

namespace TfUserpic {

namespace {

struct LocalAvatar {
	QImage image;
	Ui::PeerUserpicView view;
};

QCache<QString, LocalAvatar> &AvatarCache() {
	static auto cache = QCache<QString, LocalAvatar>(128);
	return cache;
}

QString AvatarDirectory() {
	return cWorkingDir() + u"tdata/teleforge/local_avatars/"_q;
}

QString AvatarPath(not_null<const PeerData*> peer) {
	return AvatarDirectory() + QString::number(peer->session().userId().bare)
		+ u'_' + QString::number(peer->id.value) + u".png"_q;
}

} // namespace

bool HasLocalAvatar(not_null<const PeerData*> peer) {
	return QFile::exists(AvatarPath(peer));
}

bool SetLocalAvatar(not_null<PeerData*> peer, const QString &file) {
	const auto path = AvatarPath(peer);
	if (file.isEmpty()) {
		if (QFile::exists(path) && !QFile::remove(path)) return false;
	} else {
		auto reader = QImageReader(file);
		reader.setAutoTransform(true);
		const auto size = reader.size();
		if (size.isEmpty() || qint64(size.width()) * size.height() > 32'000'000) return false;
		const auto image = reader.read();
		if (image.isNull() || !QDir().mkpath(AvatarDirectory())) return false;
		const auto side = std::min(image.width(), image.height());
		auto square = image.copy((image.width() - side) / 2,
			(image.height() - side) / 2, side, side);
		if (side > 256) square = square.scaled(256, 256, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		auto output = QSaveFile(path);
		if (!output.open(QIODevice::WriteOnly) || !square.save(&output, "PNG") || !output.commit()) return false;
	}
	AvatarCache().remove(path);
	peer->session().changes().peerUpdated(peer, Data::PeerUpdate::Flag::Photo);
	return true;
}

bool PaintLocalAvatar(not_null<const PeerData*> peer, QPainter &p,
		QPoint position, int size, Ui::PeerUserpicShape shape) {
	const auto path = AvatarPath(peer);
	auto &cache = AvatarCache();
	auto entry = cache.object(path);
	if (!entry) {
		entry = new LocalAvatar{ QImage(path), {} };
		cache.insert(path, entry);
	}
	if (entry->image.isNull()) return false;
	Ui::ValidateUserpicCache(entry->view, &entry->image, nullptr,
		size * style::DevicePixelRatio(), shape);
	p.drawImage(QRect(position, QSize(size, size)), entry->view.cached);
	return true;
}

bool ShouldOverrideShape(Ui::PeerUserpicShape shape) {
	using Shape = Ui::PeerUserpicShape;
	switch (shape) {
	case Shape::Circle:
	case Shape::Auto:
		return true;
	case Shape::Monoforum:
	case Shape::Forum:
		return TfSettings::getInstance().singleCornerRadius();
	}
	return false;
}

int ComputeRadius(int pixelSize) {
	const auto corners = TfUiSettings::getAvatarCorners();
	if (corners >= TfUiSettings::kMaxAvatarCorners) return pixelSize / 2;
	if (corners <= 0) return 0;
	return int(double(corners) / TfUiSettings::kMaxAvatarCorners * pixelSize / 2.0);
}

double ComputeRadiusF(double size) {
	const auto corners = TfUiSettings::getAvatarCorners();
	if (corners >= TfUiSettings::kMaxAvatarCorners) return size / 2.0;
	if (corners <= 0) return 0.0;
	return double(corners) / TfUiSettings::kMaxAvatarCorners * size / 2.0;
}

bool IsCircle() {
	return TfUiSettings::getAvatarCorners() >= TfUiSettings::kMaxAvatarCorners;
}

QImage RoundImage(QImage &&image) {
	const auto side = std::min(image.width(), image.height());
	const auto r = ComputeRadius(side);
	if (r >= side / 2) {
		return Images::Circle(std::move(image));
	} else if (r <= 0) {
		return std::move(image);
	}
	return Images::Round(std::move(image), Images::CornersMask(r));
}

uint8 PackedState() {
	return uint8(TfUiSettings::getAvatarCorners() & 0x1F)
		| (TfSettings::getInstance().singleCornerRadius() ? 0x20 : 0);
}

void PaintShape(QPainter &p, int x, int y, int size) {
	const auto corners = TfUiSettings::getAvatarCorners();
	if (corners >= TfUiSettings::kMaxAvatarCorners) {
		p.drawEllipse(x, y, size, size);
	} else if (corners <= 0) {
		p.drawRect(x, y, size, size);
	} else {
		const auto r = double(corners) / TfUiSettings::kMaxAvatarCorners * size / 2.0;
		p.drawRoundedRect(x, y, size, size, r, r);
	}
}

void PaintShape(QPainter &p, const QRectF &rect) {
	const auto corners = TfUiSettings::getAvatarCorners();
	if (corners >= TfUiSettings::kMaxAvatarCorners) {
		p.drawEllipse(rect);
	} else if (corners <= 0) {
		p.drawRect(rect);
	} else {
		const auto r = double(corners) / TfUiSettings::kMaxAvatarCorners
			* std::min(rect.width(), rect.height()) / 2.0;
		p.drawRoundedRect(rect, r, r);
	}
}

QPointF OnlineBadgePosition(int photoSize, double badgeSize, double stroke) {
	const auto corners = TfUiSettings::getAvatarCorners();
	const auto r = double(corners) / TfUiSettings::kMaxAvatarCorners * photoSize / 2.0;
	const auto edge = photoSize - r * (1.0 - std::cos(M_PI / 4.0));
	const auto maxPos = (stroke > 0)
		? photoSize - badgeSize / 2.0 - (badgeSize / 2.0 + stroke / 2.0) / std::sqrt(2.0)
		: double(photoSize) - badgeSize;
	const auto pos = std::min(edge - badgeSize / 2.0, maxPos);
	return QPointF(pos, pos);
}

QRect OnlineBadgeRect(int photoSize, int badgeSize, int stroke) {
	const auto pos = OnlineBadgePosition(photoSize, badgeSize, stroke);
	return QRect(
		int(base::SafeRound(pos.x())),
		int(base::SafeRound(pos.y())),
		badgeSize,
		badgeSize);
}

void ApplyFrameRounding(
		::Media::Streaming::FrameRequest &request,
		std::array<QImage, 4> &cornersCache,
		QImage &ellipseCache,
		QSize size) {
	const auto minSide = std::min(size.width(), size.height());
	const auto r = ComputeRadius(minSide);
	const auto ratio = style::DevicePixelRatio();
	if (r > 0 && r < minSide / 2) {
		if (cornersCache[0].width() != r * ratio) {
			cornersCache = Images::CornersMask(r);
		}
		request.rounding = Images::CornersMaskRef(cornersCache);
	} else if (r >= minSide / 2) {
		if (ellipseCache.size() != request.outer) {
			ellipseCache = Images::EllipseMask(size);
		}
		request.mask = ellipseCache;
	}
}

} // namespace TfUserpic
